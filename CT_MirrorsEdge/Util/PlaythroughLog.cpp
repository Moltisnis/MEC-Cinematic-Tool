#include "PlaythroughLog.h"
#include "Util.h"
#include "GameState.h"
#include "QuickStart.h"
#include "../Camera/StoryReads.h"
#include "../imgui/imgui.h"
#include <Windows.h>
#include <psapi.h>
#include <atomic>
#include <intrin.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

// The playthrough log's rings, writer and file (see PlaythroughLog.h; the design and its two reviews are in
// Playthrough_2026-11-23). The game-side producers are in PlaythroughSources.cpp.
//
// Rules this file keeps (from the reviews):
// - Producers: every read of memory that may be bad goes into a stack record first (CopyGuarded, under __try); then
//   a slot is claimed, the record copied in, and published with a compare-exchange. Nothing between the claim and the
//   publish can fault, and the publish is never inside a __try. A full ring drops the line and counts it.
// - One consumer: only the writer drains the rings, holding the consumer token. The crash path drains only when it
//   can take the token (or already holds it: a crash on the writer); OnProcessExit takes it by force (every other
//   thread is gone then).
// - The writer takes no lock a game thread takes (not weather's, not the log's, not the failed-hooks list's), never
//   calls util::log (its CT.log lines go through the mailbox printed by StampPresent), never calls game code and
//   reads the game only through gamestate::Paused / Loading and util::hooks::LoadScreenShown, and only after the
//   first Present.
// - The formatter uses no C runtime and no heap (only memcpy / memmove / memset, which take no locks), so the crash
//   path and the process end can use it.
// - Every slot field is bounds-checked before it's formatted (a slot skipped as stuck can be torn).
// - No file gets the Windows account's folder (the privacy review of 2026-11-29): the header's paths, the config text,
//   every CT.log and [CRASH] line go through MaskProfile, the modules are written as file names with a location class,
//   and the listener masks the message Strings it copies (PlaythroughSources.cpp). Since its third round the masks also
//   take the account's known folders, its folder name anywhere, a loose profile's neighbours and the persona names the
//   private messages carry (kept in memory only); a type not in the table is written with its class names only.

namespace playlog
{
  bool g_On = false;
}

using namespace playlog;

namespace
{
  // ---------------------------------------------------------------------------------------------------------------
  // Sizes and caps
  // ---------------------------------------------------------------------------------------------------------------
  const unsigned MainCap = 8192, PrioCap = 512;
  const int SlotBytes = 512;
  const int BufferBytes = 1 << 20;
  const int LineRoom = 64 * 1024;          // kept free before each line (a line is far smaller)
  const int HeaderRoom = 256 * 1024;       // before a header (the config text, the modules)
  const int ConfigMost = 12 * 1024;
  const int MissionsMost = 256, EntitiesMost = 4096, VoicesMost = 256, RepeatsMost = 1024, ThreadsMost = 64,
    WriterThreadsMost = 256, UnknownTypesMost = 256, PartsMost = 16, MissionEventsMost = 40, MarksMost = 32;
  const int HistBins = 981;                // 0 - 200 ms by 0.25 ms (800), 200 - 2000 ms by 10 ms (180), more (1)
  const __int64 RepeatWindowMs = 2000;     // the same line again within this long: left out, counted
  const __int64 StuckMs = 1000;            // a slot claimed and not published this long is skipped
  const __int64 StallMs = 2000, ResumeMs = 500;
  __int64 StatsMs = 60000, ClockMs = 600000;   // (variables only for the harness' shorter runs)
  const DWORD WakeMs = 100;
  unsigned __int64 g_PartCap = 256ull << 20;        // a new part at 256 MB
  unsigned __int64 g_SessionCap = 2ull << 30;       // then lifeline mode
  unsigned __int64 g_LifelineFree = 2ull << 30;     // free disk under this: lifeline
  unsigned __int64 g_StopFree = 512ull << 20;       // under this: a last line, then nothing more

  // ---------------------------------------------------------------------------------------------------------------
  // Slots
  // ---------------------------------------------------------------------------------------------------------------
  enum Variant : unsigned char { V_Generic = 1, V_Raw, V_Fields, V_Msg, V_Ct };

  struct Stamp
  {
    __int64 Qpc;
    unsigned Tid;
    unsigned Frame;
    float Place[3];
    unsigned short Kind;
    unsigned char Variant;
    unsigned char HasPlace;
  };

  const unsigned char Given = 0x80;        // GenericBody::Trunc: a string was passed (even "")
  struct GenericBody
  {
    __int64 V[4];
    unsigned char Len[2];
    unsigned char Trunc[2];                // Given | 0 whole, 1 longer than TextMost, 2 cut by a fault
    char S[2][TextMost];
  };
  struct RawBody
  {
    __int64 A, B;
    unsigned short Size;
    unsigned char Trunc;
    unsigned char Pad[5];
    unsigned char Bytes[RawMost];
  };
  const int CtLineMost = 4096;             // a CT.log line's characters kept (as Log.cpp's own line buffer), in parts
  struct CtBody
  {
    unsigned short Len;
    unsigned char Type;                    // 0 "", 1 [WARNING], 2 [ERROR], 3 [OK], 4 other
    unsigned char Trunc;                   // the whole line was longer than CtLineMost (or unformattable)
    unsigned short Part, Parts;            // a long line's part (1 ..) of Parts (0, 0: a line of one part)
    unsigned LineId;                       // the whole line's hash: its parts' common id
    char Text[CtMost + 1];
  };
  union Body
  {
    GenericBody G;
    RawBody R;
    Fields F;
    MsgRecord M;
    CtBody C;
  };
  struct Slot
  {
    std::atomic<unsigned __int64> Seq;
    Stamp St;
    Body B;
  };
  static_assert(sizeof(Slot) <= SlotBytes, "a ring slot is 512 bytes at most");

  struct FieldEntry
  {
    const char* Key;
    __int64 V;
    unsigned char Type;
    unsigned char Trunc;
    unsigned short Len;
    unsigned Aux;
  };
  static_assert(sizeof(FieldEntry) == 24 && FieldEntryBytes == 24, "a field is 24 bytes (PlaythroughLog.h FieldsRoom)");
  enum FieldType : unsigned char { FT_Int = 1, FT_Uint, FT_Hex, FT_Bool, FT_Float, FT_Vec3, FT_Str, FT_Bytes, FT_Null };
  const int FieldBytes = (int)sizeof(FieldEntry);

  struct Ring
  {
    Slot* Slots;
    unsigned Cap, Mask;
    alignas(64) std::atomic<unsigned __int64> Head;
    alignas(64) std::atomic<unsigned __int64> Tail;   // the consumer's (atomic for the readers: stats, the status)
    std::atomic<unsigned> Peak;
    unsigned __int64 StuckPos;                        // the writer's
    __int64 StuckSince;
    bool StuckSeen;
  };
  Ring g_Main, g_Prio;

  // ---------------------------------------------------------------------------------------------------------------
  // The writer's tables (in one VirtualAlloc block, made only when on): about 6.4 MB committed up front (the design said
  // 5.5 MB; the harness prints sizeof(Big)), fixed, never grown
  // ---------------------------------------------------------------------------------------------------------------
  struct BatchItem { __int64 Qpc; unsigned __int64 Pos; int RingIndex; int Pad; };
  struct MissionEntry
  {
    __int64 Entity, SeenQpc, StartQpc;
    __int64 Index;
    bool Running, RunKnown, Gone, Used;
    int NameLen;
    char Name[64];
  };
  struct EntityEntry { __int64 Entity; __int64 MadeQpc; int Kind; int Used; };
  struct VoiceEntry { __int64 Node; __int64 SlotNo; __int64 StartQpc; int Used; int Pad; };
  struct RepeatEntry
  {
    unsigned __int64 Hash;
    __int64 LastQpc, FirstSupQpc, LastSupQpc;
    unsigned N;
    unsigned short Kind;
    unsigned char KeyLen, Pad;
    char Key[48];
  };
  struct ThreadSeen { DWORD Tid; unsigned Roles; };
  struct UnknownType { unsigned Id; unsigned Count; unsigned Managers; unsigned Pad; };
  struct MissionEvent { __int64 Qpc; int What; int NameLen; char Name[48]; };   // What: 1 start 2 stop 3 over 4 abort
  struct Mark { __int64 Qpc; __int64 Number; };
  struct Big
  {
    Slot Main[MainCap];
    Slot Prio[PrioCap];
    char Buffer[BufferBytes];
    BatchItem Batch[MainCap + PrioCap];
    BatchItem Sorted[MainCap + PrioCap];
    MissionEntry Missions[MissionsMost];
    EntityEntry Entities[EntitiesMost];
    VoiceEntry Voices[VoicesMost];
    RepeatEntry Repeats[RepeatsMost];
    ThreadSeen Threads[WriterThreadsMost];
    UnknownType Unknown[UnknownTypesMost];
    MissionEvent MissionEvents[MissionEventsMost];
    Mark Marks[MarksMost];
    std::atomic<unsigned> MsgCounts[MsgTypesMost][M_Count][O_Count];
    std::atomic<unsigned> Hist[HistBins];
    unsigned HistLast[HistBins];
    char Summary[32 * 1024];
    // config.ini's text as it was read (Init, ConfigSaved; g_ConfigActive's is the current one), kept unmasked in
    // memory and masked where it is written (the fourth privacy round's item 3): each header masks it with the masks'
    // tables of then (a persona learned since its read too), and ConfigSaved masks the current text and the new one at
    // once, so it never compares two texts masked at different times
    char ConfigRaw[2][ConfigMost + 1];
    char ConfigOld[ConfigMost + 1];        // ConfigSaved's: the current text and the new one, masked now
    char ConfigNew[ConfigMost + 1];
    char ConfigHeader[ConfigMost + 1];     // the header's (the writer, holding the token): the current text masked
    unsigned char Chunk[64 * 1024];
    char MailQueue[4][256];
    char LastCrash[200];
  };
  Big* g_Big = nullptr;

  // ---------------------------------------------------------------------------------------------------------------
  // The message table (PlaythroughMessages.inc, generated): names, categories and decoders
  // ---------------------------------------------------------------------------------------------------------------
  struct MsgRow { unsigned Id; int Category; unsigned Size; const char* Name; const char* Label; unsigned Flags; int Decoder; };
  const MsgRow g_MsgRows[] =
  {
#define PTM_MESSAGE(id, category, size, realm, name, flags, str0, str1, str2, obj0, obj1, decoder) \
    { id, category, size, name, nullptr, flags, decoder },
#define PTM_EXTRA(id, category, size, label, flags, str0, str1, str2, obj0, obj1, decoder) \
    { id, category, size, nullptr, label, flags, decoder },
#include "PlaythroughMessages.inc"
    { 0, 0, 0, nullptr, nullptr, 0, 0 }
  };
  const int MsgRowCount = (int)(sizeof(g_MsgRows) / sizeof(g_MsgRows[0])) - 1;
  struct CatRow { unsigned Id; const char* Name; unsigned Flags; };
  const CatRow g_CatRows[] =
  {
#define PTM_CATEGORY(index, id, name, flags, group, note) { id, name, flags },
#include "PlaythroughMessages.inc"
    { 0xFFFFFFFFu, nullptr, 0 }
  };
  const int CatRowCount = (int)(sizeof(g_CatRows) / sizeof(g_CatRows[0])) - 1;
  struct DecRow { int Id; const char* Name; const char* Source; };
  const DecRow g_DecRows[] =
  {
#define PTM_DECODER(id, name, source) { id, name, source },
#include "PlaythroughMessages.inc"
    { -1, nullptr, nullptr }
  };
  const int DecRowCount = (int)(sizeof(g_DecRows) / sizeof(g_DecRows[0])) - 1;
  struct FieldRow { int Decoder; int Offset; int Kind; const char* Name; int Arg; };
  const FieldRow g_FieldRows[] =
  {
#define PTM_FIELD(decoder, offset, kind, name, arg) { decoder, offset, kind, name, arg },
#include "PlaythroughMessages.inc"
    { -1, 0, 0, nullptr, 0 }
  };
  const int FieldRowCount = (int)(sizeof(g_FieldRows) / sizeof(g_FieldRows[0])) - 1;
  struct EnumRow { int Decoder; int Offset; unsigned Value; const char* Name; };
  const EnumRow g_EnumRows[] =
  {
#define PTM_ENUM(decoder, offset, value, name) { decoder, offset, (unsigned)(value), name },
#include "PlaythroughMessages.inc"
    { -1, 0, 0, nullptr }
  };
  const int EnumRowCount = (int)(sizeof(g_EnumRows) / sizeof(g_EnumRows[0])) - 1;

  // The row of a type id: the PTM_MESSAGE rows are sorted by id; the PTM_EXTRA rows follow them
  int MsgRowOf(unsigned id)
  {
    int lo = 0, hi = PTM_MESSAGE_COUNT - 1;
    if (hi >= MsgRowCount) hi = MsgRowCount - 1;
    while (lo <= hi)
    {
      int mid = (lo + hi) / 2;
      if (g_MsgRows[mid].Id == id) return mid;
      if (g_MsgRows[mid].Id < id) lo = mid + 1; else hi = mid - 1;
    }
    for (int i = PTM_MESSAGE_COUNT; i < MsgRowCount; ++i)
      if (g_MsgRows[i].Id == id) return i;
    return -1;
  }
  const char* CategoryName(unsigned id)
  {
    int lo = 0, hi = CatRowCount - 1;
    while (lo <= hi)
    {
      int mid = (lo + hi) / 2;
      if (g_CatRows[mid].Id == id) return g_CatRows[mid].Name;
      if (g_CatRows[mid].Id < id) lo = mid + 1; else hi = mid - 1;
    }
    return nullptr;
  }
  const DecRow* DecoderOf(int id)
  {
    for (int i = 0; i < DecRowCount; ++i)
      if (g_DecRows[i].Id == id) return &g_DecRows[i];
    return nullptr;
  }
  const char* EnumName(int decoder, int offset, unsigned value)
  {
    for (int i = 0; i < EnumRowCount; ++i)
      if (g_EnumRows[i].Decoder == decoder && g_EnumRows[i].Offset == offset && g_EnumRows[i].Value == value)
        return g_EnumRows[i].Name;
    return nullptr;
  }
  const char* FlagNameOf(unsigned hash)
  {
    int index = story_reads::StoryFlagIndex(hash);
    if (index < 0) return nullptr;
    const char* name = story_reads::StoryFlagName(index);
    return name && name[0] ? name : nullptr;
  }

  // ---------------------------------------------------------------------------------------------------------------
  // The kinds' names and their Note keys (in Kind's order; checked at Init)
  // ---------------------------------------------------------------------------------------------------------------
  struct KindInfo
  {
    int Kind;
    const char* Name;
    unsigned char Prio, Flush;
    const char* Key[4];
    char Fmt[4];                           // 'x' hex, 'i' integer, 'b' bool, 'm' a thousandth (3 decimals)
    const char* SKey[2];
  };
#define KI(kind, name, prio, flush, ka, fa, kb, fb, kc, fc, kd, fd, s1, s2) \
  { kind, name, prio, flush, { ka, kb, kc, kd }, { fa, fb, fc, fd }, { s1, s2 } }
  const KindInfo g_Kinds[K_Count] =
  {
    KI(K_None, "none", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_MissionSeen, "mission.seen", 0, 0, "entity", 'x', "index", 'i', "sublevel", 'x', "presublevel", 'x', "name", 0),
    KI(K_MissionState, "mission.state", 0, 0, "entity", 'x', "running", 'i', "step", 'i', 0, 0, "before", "after"),
    KI(K_MissionGone, "mission.gone", 0, 0, "entity", 'x', 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_MissionOver, "mission.over", 1, 1, "entity", 'x', "completed", 'b', "aborted", 'b', 0, 0, 0, 0),
    KI(K_MissionAbort, "mission.abort", 1, 1, "entity", 'x', 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_MissionWorld, "mission.world", 0, 0, "entity", 'x', "in", 'i', "which", 'i', 0, 0, 0, 0),
    KI(K_MissionStart, "mission.start", 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_MissionStop, "mission.stop", 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_Checkpoint, "checkpoint.set", 0, 0, "transform", 'x', 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_Msg, "msg", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_LevelLoad, "level.load", 1, 1, "world", 'x', "level", 'x', "data", 'x', 0, 0, "name", "alt_name"),
    KI(K_LevelUnload, "level.unload", 1, 1, "world", 'x', "level", 'x', 0, 0, 0, 0, "name", 0),
    KI(K_LoadScreenShow, "loadscreen.show", 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_LoadScreenHide, "loadscreen.hide", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_SubLevelEvent, "sublevel.event", 0, 0, "entity", 'x', "event", 'x', "from_mission", 'b', "caller_rva", 'x', "bundle",
      "phase_before"),
    KI(K_SubLevelGone, "sublevel.gone", 0, 0, "entity", 'x', 0, 0, 0, 0, 0, 0, "bundle", 0),
    KI(K_SubLevelUnload, "sublevel.unload", 0, 0, "id", 'x', "container", 'x', "from_streaming_update", 'b', 0, 0, "name", 0),
    KI(K_Bundle, "bundle", 0, 0, "what", 'i', "compartment", 'x', "parent", 'x', "kind", 'i', "name", 0),
    KI(K_Pause, "pause", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_Loading, "loading", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_SpawnerMade, "spawner.made", 0, 0, "entity", 'x', "data", 'x', "max", 'i', "team", 'i', "template", "template2"),
    KI(K_SpawnerGone, "spawner.gone", 0, 0, "entity", 'x', 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_CharGone, "char.gone", 0, 0, "entity", 'x', 0, 0, 0, 0, 0, 0, "class", 0),
    KI(K_ClientCharGone, "clientchar.gone", 0, 0, "entity", 'x', 0, 0, 0, 0, 0, 0, "class", 0),
    KI(K_DroneGone, "drone.gone", 0, 0, "entity", 'x', 0, 0, 0, 0, 0, 0, "class", 0),
    KI(K_VehicleGone, "vehicle.gone", 0, 0, "entity", 'x', 0, 0, 0, 0, 0, 0, "class", 0),
    KI(K_DestroyRequest, "destroy.request", 0, 0, "entity", 'x', "owner", 'x', "caller_rva", 'x', 0, 0, "class", 0),
    KI(K_BodyDead, "body.dead", 0, 0, "body", 'x', 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_FaithDamage, "faith.damage", 0, 0, "component", 'x', "info", 'x', 0, 0, 0, 0, 0, 0),
    KI(K_FaithDamageRaw, "faith.damage.raw", 0, 0, "component", 'x', "info", 'x', 0, 0, 0, 0, 0, 0),
    KI(K_AlertLevel, "alert.level", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_VoiceLine, "voice.line", 0, 0, "node", 'x', "wave", 'x', "slot", 'i', "queued", 'b', "sound", "kind"),
    KI(K_VoiceStart, "voice.start", 0, 0, "node", 'x', "slot", 'i', 0, 0, 0, 0, 0, 0),
    KI(K_VoiceEnd, "voice.end", 0, 0, "node", 'x', "slot", 'i', 0, 0, 0, 0, 0, 0),
    KI(K_FaithPos, "faith.pos", 0, 0, "soldier", 'x', 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_FaithJump, "faith.jump", 0, 0, "soldier", 'x', 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_FaithSoldier, "faith.soldier", 1, 0, "from", 'x', "to", 'x', 0, 0, 0, 0, "why", 0),
    KI(K_FaithHealth, "faith.health", 0, 0, "health", 'm', 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_Ct, "ct", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_Crash, "crash", 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_FrameHitch, "frame.hitch", 0, 0, "ms", 'm', "loading", 'b', "load_msgs", 'b', 0, 0, 0, 0),
    KI(K_FrameGap, "frame.gap", 0, 0, "ms", 'm', "loading", 'b', "paused", 'b', "load_msgs", 'b', 0, 0),
    KI(K_FrameStats, "frame.stats", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_FrameStall, "frame.stall", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_FrameResume, "frame.resume", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_Tools, "tools", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_UserMark, "user.mark", 1, 1, "number", 'i', 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_Config, "config", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, "line", "section"),
    KI(K_Sources, "sources", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, "text", 0),
    KI(K_Listener, "listener", 1, 0, "manager", 'i', "handle", 'x', "categories", 'i', "result", 'x', "text", 0),
    KI(K_QuitStarted, "quit.started", 1, 1, "quit_state", 'i', "ticket", 'i', 0, 0, 0, 0, 0, 0),
    KI(K_ExitHangKill, "exit.hangkill", 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_ExitStop, "exit.stop", 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_ExitProcess, "exit.process", 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_SessionHeader, "session.header", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_SessionStats, "session.stats", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_SessionClock, "session.clock", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_SessionSummary, "session.summary", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_Repeat, "repeat", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_Thread, "thread", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    KI(K_LogNote, "log.note", 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, "text", 0),
    KI(K_Info, "info", 0, 0, "a", 'x', "b", 'x', "c", 'x', "d", 'x', "text", "text2"),
  };
#undef KI
  const char* const DefaultKeys[4] = { "a", "b", "c", "d" };
  const char* const DefaultSKeys[2] = { "s1", "s2" };

  // ---------------------------------------------------------------------------------------------------------------
  // State
  // ---------------------------------------------------------------------------------------------------------------
  __int64 g_Freq = 1, g_Qpc0 = 0;
  unsigned __int64 g_Tsc0 = 0;
  unsigned __int64 g_Wall0 = 0;            // local time at g_Qpc0 (100 ns since 1601), re-based by session.clock
  unsigned __int64 g_WallStart = 0;        // the session's start, as read then
  DWORD g_Pid = 0;
  char g_Session[20];
  wchar_t g_Folder[MAX_PATH], g_Parent[MAX_PATH], g_ConfigPath[MAX_PATH], g_WinDir[MAX_PATH], g_ExePath[MAX_PATH],
    g_DllPath[MAX_PATH], g_Stem[96];
  char g_StemUtf8[192], g_FileNameUtf8[256], g_ExeUtf8[MAX_PATH * 3], g_DllUtf8[MAX_PATH * 3], g_FolderUtf8[MAX_PATH * 3];
  // The masks' tables (MaskProfile; the privacy reviews of 2026-11-29 and their third round), made once in Init before
  // g_On and only read after (the persona slots excepted: published with atomics). A path the mask looks for, in one
  // spelling (UTF-8 or the ANSI code page's; Len 0: none, or the same bytes as the other): its bytes and CutAfter, the
  // byte index a cut one at a text's end has to reach past to be masked (the profile's last separator: a cut one that
  // reaches into the account's name; a known folder's root). A name the mask looks for as a path segment (the
  // account's folder name): its lower and upper case spellings of one length (each byte matches either, any ASCII case
  // too). Each spelling of a path or a name is the wide string's own conversion, so a DBCS code page's 0x5C trail byte
  // is never taken for a separator there.
  struct MaskPath { char Text[MAX_PATH * 3]; int Len; int CutAfter; };
  struct MaskName { char Lo[MAX_PATH * 3]; char Up[MAX_PATH * 3]; int Len; };
  // The Windows account's folder (%USERPROFILE%): [0] UTF-8, [1] ANSI; g_ProfileLoose: it lies outside a "\Users\"
  // folder (the \Users\<name> rule can't mask it: a whole match may end at any byte that can't go on a name, and the
  // segment after its parent folder, g_ProfParent, is masked as \Users\'s is; a parent that is a drive's root isn't
  // used).
  // g_Name: the account's names, each in up to 6 spellings: its last segment (the account's folder name), the part of
  // that before its last '.' ("<name>.<DOMAIN>", "<name>.000"), the Windows user name (%USERNAME%) and the folder's
  // 8.3 name (the fourth privacy round's item 6 and nit), masked as a path segment anywhere (one of NameWordMin bytes
  // or more as a word too: NameSegmentAt).
  MaskPath g_Profile[2], g_ProfParent[2];
  bool g_ProfileLoose = false;
  MaskName g_Name[24];
  int g_NameCount = 0;
  const int NameWordMin = 6;
  wchar_t g_MaskProfileW[MAX_PATH];        // the profile the tables were made from (the known folders' "outside" test)
  // The Windows user name and the profile folder's 8.3 name (Init; "" none), the masks' names besides the folder's
  wchar_t g_UserNameW[MAX_PATH], g_ShortLeafW[MAX_PATH];
  // The account's known folders outside the profile (SHGetKnownFolderPath at Init; a moved or redirected Documents
  // holds the game's saves): each its two spellings and its "%DOCUMENTS%" ... text; g_KnownW the folders the masks are
  // made from, g_KnownRealW the ones Init read ("" none)
  const int KnownMost = 6;
  MaskPath g_Known[KnownMost][2];
  const char* g_KnownWhat[KnownMost];
  int g_KnownCount = 0;
  wchar_t g_KnownW[KnownMost][MAX_PATH], g_KnownRealW[KnownMost][MAX_PATH];
  // The ANSI code page's DBCS lead bytes (IsDBCSLeadByteEx, Init): where a \Users\ or parent rule name ends, a 0x5C
  // after one is its character's trail byte, not a separator
  bool g_Lead[256];
  // Persona names (the third privacy round's item 5): the Strings of the private messages that carried them in the
  // 2026-11-24 run (the .inc's PTM_PERSONA rows), copied here by the listener (AddPersona) and never into a record or a
  // file; masked as "<persona>". Fixed slots, each written once: a slot is claimed (g_PersonaClaimed), filled, then
  // published (State 2, a release); readers take only published ones. One that finds no slot, or is shorter than
  // PersonaMin, is counted and not masked; so is one with a control byte inside it (rejected; trailing ones are left
  // off) and one longer than PersonaMost (cut: its first PersonaMost bytes kept; the fourth round's nits).
  const int PersonaSlots = 16, PersonaMin = 3;
  struct PersonaSlot { std::atomic<int> State; int Len; char Lo[PersonaMost]; };
  PersonaSlot g_Personas[PersonaSlots];
  std::atomic<int> g_PersonaClaimed{ 0 };
  std::atomic<unsigned> g_PersonaFull{ 0 }, g_PersonaShort{ 0 }, g_PersonaRejected{ 0 }, g_PersonaCut{ 0 };
  // The header's g_ExeUtf8 and g_DllUtf8 are file names only, g_FolderUtf8 "Cinematic Tools\Playthrough" or the
  // folder's own name (the third privacy round's item 1), with their location classes (g_Folder, g_ExePath and
  // g_DllPath stay whole: the files are made and read by them); the folders the header's modules are classed by (no
  // trailing separator; "" not known)
  const char* g_FolderIn = "?";
  const char* g_ExeIn = "?";
  const char* g_DllIn = "?";
  wchar_t g_ProfileW[MAX_PATH], g_GameDirW[MAX_PATH], g_ProgramFilesW[3][MAX_PATH], g_ProgramDataW[MAX_PATH];
  __int64 g_ExeBase = 0;
  char g_Build[16];                        // the DLL file's SHA-256, first 12 hex digits ("" until read)
  unsigned __int64 g_DllBytes = 0;
  HANDLE g_Wake = nullptr, g_WriterThread = nullptr;
  DWORD g_WriterTid = 0;
  std::atomic<bool> g_Presented{ false };
  std::atomic<bool> g_Opened{ false };     // released by the writer once g_FileNameUtf8 is set
  std::atomic<HANDLE> g_File{ nullptr };
  std::atomic<int> g_PartNow{ 0 };
  HANDLE g_Parts[PartsMost];
  int g_PartCount = 0;
  std::atomic<DWORD> g_Token{ 0 };          // the consumer token: the thread draining the rings
  std::atomic<unsigned> g_FlushAsked{ 0 }, g_FlushDone{ 0 };
  std::atomic<bool> g_Boosted{ false };
  std::atomic<int> g_ConfigActive{ 0 };
  std::atomic<int> g_Marks{ 0 };
  std::atomic<bool> g_StopAsked{ false };

  // The buffer (the writer's, or the crash path's while it holds the token): written to the file up to Written,
  // whole lines up to Filled. Plain globals: OnProcessExit reads what a killed writer left.
  volatile LONG g_BufWritten = 0, g_BufFilled = 0;
  volatile LONG g_InFlight = 0, g_InFlightLen = 0;
  volatile __int64 g_SizeBefore = 0;       // the part's size before the WriteFile in flight
  unsigned __int64 g_PartBytes = 0, g_SessionBytes = 0;
  volatile const Slot* g_Formatting = nullptr;  // the slot being formatted (skipped by the crash path's drain)

  // Counters (per kind). Noted: a producer made a line; dropped: its ring was full; lost: claimed but skipped as stuck
  // (or no room); suppressed: a repeat (or a gone mission's state); skipped: lifeline mode or no file. Written: lines.
  std::atomic<unsigned __int64> g_Noted[K_Count], g_Dropped[K_Count], g_Lost[K_Count], g_Written[K_Count],
    g_Suppressed[K_Count], g_Skipped[K_Count];
  std::atomic<unsigned __int64> g_LostStuck{ 0 }, g_Torn{ 0 }, g_Lines{ 0 }, g_MsgLeftOut{ 0 };
  // Publishes that failed (the writer had skipped that slot as stuck): each is in g_Lost[its kind] (so each kind's
  // noted = written + dropped + lost + ...) and already in g_LostStuck, so the totals take it once (StuckNotCounted)
  std::atomic<unsigned __int64> g_LateLost{ 0 };
  // The DLL's own image (Init): a Fields key is a string literal of ours, so one outside it is a torn slot's
  __int64 g_SelfLo = 0, g_SelfHi = 0;
  bool g_NoRotate = false;                 // the crash path's drain: no new file there
  bool g_InBatch = false;                  // formatting a batch: the writer's own lines carry the batch's time
  std::atomic<unsigned __int64> g_CostSum{ 0 }, g_CostCount{ 0 }, g_CostMax{ 0 }, g_PushCalls{ 0 };
  std::atomic<unsigned> g_HistMaxBits{ 0 };
  std::atomic<unsigned __int64> g_HistFrames{ 0 };

  // Faith's place (a seqlock; one publisher at a time by a try-flag) and the frame
  std::atomic<unsigned> g_PlaceSeq{ 0 };
  std::atomic<int> g_PlaceBusy{ 0 };
  std::atomic<unsigned> g_PlaceBits[3];
  std::atomic<int> g_PlaceHas{ 0 };
  std::atomic<unsigned> g_Frame{ 0 };

  // Heartbeats (QPC), the main view's frame count at each (frame.stall's game_frames) and the tools' state
  std::atomic<__int64> g_BeatPresent{ 0 }, g_BeatGame{ 0 }, g_BeatServer{ 0 };
  std::atomic<unsigned> g_BeatFrame[3];     // [present, game, server], as the writer's beats
  // The messages' loading state (MsgLoad / MsgLoading): g_MlState holds the start's event (ML_*, 0 off) in its low 8
  // bits and a count of its changes above them, so a new period (of the same kind too) is a new value and the writer
  // clears only the period it read (the 2026-11-29 review's nit: CAS on the kind alone could clear a new start); when
  // it started, when a level loaded inside it and when an EnteredIngame ended one (QPC, 0 none). The two time ends:
  // MsLoadAfterLevel after a level loaded, MsLoadMost at most.
  std::atomic<unsigned> g_MlState{ 0 };
  std::atomic<__int64> g_MlSince{ 0 }, g_MlLevelAt{ 0 }, g_MlEndAt{ 0 };
  __int64 MsLoadAfterLevel = 10000, MsLoadMost = 120000;   // (variables only for the harness' shorter runs)
  std::atomic<int> g_ToolCam{ -1 }, g_ToolReplay{ -1 }, g_WeatherRain{ -1 }, g_WeatherSnowy{ -1 };
  std::atomic<unsigned> g_WeatherAmountBits{ 0 };

  // Threads' roles (producers write, the writer reads)
  std::atomic<DWORD> g_ThreadTid[ThreadsMost];
  std::atomic<unsigned> g_ThreadRoles[ThreadsMost];

  // The writer's CT.log mailbox: 0 empty, 1 being filled, 2 full (StampPresent prints it)
  std::atomic<int> g_MailState{ 0 };
  char g_MailText[256];

  // The writer's own state (with the token held)
  unsigned __int64 g_N = 0, g_NCommitted = 0;
  __int64 g_LastQpc = 0;
  char g_Level[128];
  int g_LevelLen = 0;
  char g_Running[64];
  int g_RunningLen = 0;
  bool g_StL = false, g_StP = false, g_StD = false, g_StR = false, g_StC = false;
  // The game's own loading state (its loading flag or a loading screen) without the messages' (g_StL has both): the
  // stall detector and the writer's priority go by it (the 2026-11-29 review: a messages' period hid a stall for up to
  // 120 s, and the quit's never ends)
  bool g_GameLoading = false;
  bool g_Lifeline = false, g_DiskStopped = false, g_FileFailed = false, g_OpenTried = false, g_FlushPending = false;
  bool g_Stats60 = false, g_StopSummaryDone = false, g_Exiting = false;
  int g_Part = 0;
  __int64 g_LastStats = 0, g_LastClock = 0, g_OpenedQpc = 0;
  unsigned __int64 g_WriteMaxTicks = 0, g_WriteErrors = 0;
  DWORD g_LastWriteError = 0;
  unsigned __int64 g_DiskFree = 0;
  int g_MailQueued = 0;
  bool g_PollsKnown = false;
  bool g_PollPaused = false, g_PollLoading = false, g_PollScreen = false;
  __int64 g_ScreenSince = 0;
  // When a game load (its loading flag or a loading screen: g_GameLoading) or a pause last ended (both off again): a
  // stall is timed from there at the earliest, so a heartbeat old because of the pause or the load isn't a stall (files
  // review 04 item 5)
  __int64 g_CalmSince = 0;
  bool g_WasBusy = false;
  int g_LastTools[5] = { -2, -2, -2, -2, -2 };
  __int64 g_LastToolsQpc = 0;
  bool g_Stalled[3] = { false, false, false };
  __int64 g_StalledAt[3] = { 0, 0, 0 };
  unsigned g_StalledFrame[3] = { 0, 0, 0 };    // the frame count at the stalled beat
  // The messages' loading state as the writer last wrote it (its g_MlState: another value is a new period)
  bool g_MlShown = false;
  unsigned g_MlShownState = 0;
  __int64 g_MlShownSince = 0;
  int g_MlShownWhy = 0;
  __int64 g_LastFrameStats = 0;
  unsigned __int64 g_LastHistFrames = 0;
  int g_WriterPriority = THREAD_PRIORITY_BELOW_NORMAL;
  unsigned __int64 g_MissionsStarted = 0, g_MissionsStopped = 0, g_MissionsOver = 0, g_MissionsAborted = 0;
  unsigned __int64 g_LoadScreens = 0, g_Pauses = 0, g_CrashLines = 0;
  int g_MissionEventAt = 0, g_MissionEventCount = 0, g_MarkAt = 0, g_MarkCount = 0;
  __int64 g_MgrAddress[M_Count] = { 0, 0, 0 };
  const char* g_EndHow = nullptr;

  // ---------------------------------------------------------------------------------------------------------------
  // Small helpers (no C runtime)
  // ---------------------------------------------------------------------------------------------------------------
  __int64 Qpc()
  {
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    return q.QuadPart;
  }
  __int64 MsOf(__int64 ticks)
  {
    if (ticks <= 0) return 0;
    return ticks / g_Freq * 1000 + ticks % g_Freq * 1000 / g_Freq;
  }
  __int64 TicksOfMs(__int64 ms) { return ms * g_Freq / 1000; }
  // The messages' loading period (MsgLoad) by time: 0 on, 1 a level loaded and no EnteredIngame within MsLoadAfterLevel,
  // 2 on longer than MsLoadMost
  int MsgLoadExpiryOf(__int64 since, __int64 level, __int64 now)
  {
    if (level && now - level > TicksOfMs(MsLoadAfterLevel)) return 1;
    return now - since > TicksOfMs(MsLoadMost) ? 2 : 0;
  }
  int MsgLoadExpiry(__int64 now)
  {
    return MsgLoadExpiryOf(g_MlSince.load(std::memory_order_relaxed), g_MlLevelAt.load(std::memory_order_relaxed), now);
  }
  // g_MlState's event (0 off), and the state after a change to what (0 off): its count one up
  inline int MlWhyOf(unsigned state) { return (int)(state & 0xFFu); }
  inline unsigned MlNext(unsigned state, int what) { return ((state & ~0xFFu) + 0x100u) | ((unsigned)what & 0xFFu); }
  unsigned __int64 Ticks100Of(__int64 ticks)
  {
    if (ticks <= 0) return 0;
    return (unsigned __int64)(ticks / g_Freq) * 10000000ull + (unsigned __int64)(ticks % g_Freq) * 10000000ull / (unsigned __int64)g_Freq;
  }
  int Len(const char* s, int most)
  {
    int n = 0;
    if (!s) return 0;
    while (n < most && s[n]) ++n;
    return n;
  }
  bool StrEq(const char* a, const char* b)
  {
    if (!a || !b) return false;
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
  }
  // A Fields key the writer may read: in the DLL's own image (keys are string literals; a slot skipped as stuck and
  // used again can be torn, its key then garbage: files review 04 item 4). The image not known (GetModuleHandleExW
  // failed in Init, not seen): any key but null.
  bool KeyOk(const char* k)
  {
    if (!g_SelfHi) return k != nullptr;
    return (__int64)k >= g_SelfLo && (__int64)k < g_SelfHi;
  }
  // The stuck slots not yet counted in g_Lost (a late publish counts its line there and in g_LateLost; one seen before
  // its skip's count gives 0 here, never below): the totals are the kinds' lost plus this (files review 04 item 8)
  unsigned __int64 StuckNotCounted()
  {
    unsigned __int64 stuck = g_LostStuck.load(), late = g_LateLost.load();
    return stuck > late ? stuck - late : 0;
  }
  bool StartsWith(const char* s, int len, const char* prefix)
  {
    int i = 0;
    for (; prefix[i]; ++i)
      if (i >= len || s[i] != prefix[i]) return false;
    return true;
  }
  void CopyZ(char* out, int size, const char* in, int len)
  {
    if (size <= 0) return;
    if (len > size - 1) len = size - 1;
    if (len < 0) len = 0;
    for (int i = 0; i < len; ++i) out[i] = in[i];
    out[len] = 0;
  }
  void WCat(wchar_t* dst, int cap, const wchar_t* src)
  {
    int n = 0;
    while (n < cap - 1 && dst[n]) ++n;
    while (n < cap - 1 && *src) dst[n++] = *src++;
    dst[n] = 0;
  }
  void WCatU(wchar_t* dst, int cap, unsigned __int64 v, int width)
  {
    wchar_t t[24];
    int n = 0;
    do { t[n++] = (wchar_t)(L'0' + v % 10); v /= 10; } while (v && n < 23);
    while (n < width && n < 23) t[n++] = L'0';
    wchar_t r[24];
    int k = 0;
    while (n) r[k++] = t[--n];
    r[k] = 0;
    WCat(dst, cap, r);
  }
  void ToUtf8(char* out, int size, const wchar_t* in)
  {
    out[0] = 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, in, -1, out, size, nullptr, nullptr);
    if (n <= 0) out[0] = 0;
    out[size - 1] = 0;
  }

  // ---------------------------------------------------------------------------------------------------------------
  // The masks (the privacy review of 2026-11-29, items 1, 2 and 6; its second round; its third round's items 1, 3, 4
  // and 5 and nits; its fourth round's items 1 to 7 and nits): at each place of a text, the first of these that matches
  // is replaced:
  //   1. the Windows account's folder (g_Profile)                                  -> "%USERPROFILE%"
  //   2. a known folder of the account's that lies outside it (g_Known)            -> "%DOCUMENTS%" ... "%DOWNLOADS%"
  //   3. a loose profile's parent folder, then its next segment (g_ProfParent)     -> "<parent>\<user>"
  //   4. "\Users\<name>" or "\Documents and Settings\<name>" (another account's too, an 8.3 name; "C:Users\", or
  //      "Users\" at the text's start or after a byte no name holds)              -> "\Users\<user>"
  //   5. one of the account's names (g_Name): a path segment, or a word (NameSegmentAt)       -> "<user>"
  //   6. a persona name the game's private messages carried (g_Personas)           -> "<persona>"
  // (5 and 6 from one place: the one that runs further, so a persona that begins with the account's name is masked
  // whole.)
  // A separator is '\', '/', %5C, %2F (or %255C, %252F encoded twice) or JSON's \u005c / \u002f, and each separator of
  // a path matches a run of them. A path's, a name's or a persona's other bytes match the text's byte as it is, or only
  // when that fails a '+' for a space or a %XX (%25XX) decoded, so a spelling that holds "%41" itself matches its own
  // text (the fourth round's item 2); ASCII case is ignored. The masks' own texts ("%USERPROFILE%", "<user>",
  // "<persona>", ...) are passed over as they are: a text masked again stays the same. Where a text's end is a cut
  // (endCut: its producer stopped it there, or a mask grew it past cap) a persona and a name as a word cut by it are
  // masked too, from 3 of their bytes (the fourth round's items 1 and 4); a profile cut past its last separator, a
  // known folder past its root and a name as a path segment are masked at any end.
  // MaskProfileIn masks a text in its buffer, MaskStream (the crash path) reads one and gives its masked bytes out: both
  // by MaskAt, which reads only forward from its place, so they agree. Plain loops over tables made in Init before g_On
  // (and the persona slots: atomics): no lock, no C runtime but memmove, no heap; any thread (the listener's,
  // MirrorCt's callers, the crash path, the writer).
  // ---------------------------------------------------------------------------------------------------------------
  inline char LowerA(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
  inline bool PathSep(char c) { return c == '\\' || c == '/'; }
  inline bool LetterA(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
  // A byte a word goes on with: an ASCII letter, or any byte of a UTF-8 (or DBCS) character. The account's name as a
  // word starts after, and ends before, any other byte (a digit, '_' and '-' among them)
  inline bool WordByte(char c) { return LetterA(c) || (unsigned char)c >= 0x80; }
  inline int HexOf(char c)
  {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
  }
  // The byte at text[at] (at < len) as a URL reads it: a percent-encoded one decoded (%XX, or %25XX encoded twice);
  // *n its bytes in the text
  inline unsigned char ByteAt(const char* text, int len, int at, int* n)
  {
    *n = 1;
    if (text[at] != '%' || at + 2 >= len) return (unsigned char)text[at];
    int h = HexOf(text[at + 1]), l = HexOf(text[at + 2]);
    if (h < 0 || l < 0) return (unsigned char)text[at];
    if (h == 2 && l == 5 && at + 4 < len && HexOf(text[at + 3]) >= 0 && HexOf(text[at + 4]) >= 0)
    {
      *n = 5;
      return (unsigned char)(HexOf(text[at + 3]) * 16 + HexOf(text[at + 4]));
    }
    *n = 3;
    return (unsigned char)(h * 16 + l);
  }
  // Whether text[at] (at < len) is a spelling's byte a or b (ASCII case ignored): the byte as it is first; only when
  // that fails, a '+' for a space (a form's URL), then a percent-encoded byte decoded, %25XX before %XX ("%2541" is "A"
  // encoded twice, or "%" and "41"). So a spelling that holds "%41" itself matches its own text, which ByteAt alone
  // read as "A" (the fourth round's item 2). Its bytes in the text (1, 3 or 5); 0: not it.
  inline int ByteMatch(const char* text, int len, int at, char a, char b)
  {
    char r = LowerA(text[at]), la = LowerA(a), lb = LowerA(b);
    if (r == la || r == lb) return 1;
    if (text[at] == '+' && (a == ' ' || b == ' ')) return 1;
    if (text[at] != '%' || at + 2 >= len) return 0;
    int h = HexOf(text[at + 1]), l = HexOf(text[at + 2]);
    if (h < 0 || l < 0) return 0;
    if (h == 2 && l == 5 && at + 4 < len)
    {
      int h2 = HexOf(text[at + 3]), l2 = HexOf(text[at + 4]);
      if (h2 >= 0 && l2 >= 0)
      {
        char d2 = LowerA((char)(h2 * 16 + l2));
        if (d2 == la || d2 == lb) return 5;
      }
    }
    char d = LowerA((char)(h * 16 + l));
    return d == la || d == lb ? 3 : 0;
  }
  // One of the masks' own texts, whole, at text[at]: its length, 0 none (passed over as it is: "<user>" isn't read as
  // a name after its '<' when the account is named "user", nor a persona inside "%USERPROFILE%")
  int PlaceholderAt(const char* text, int len, int at)
  {
    static const char* const Words[9] = { "%USERPROFILE%", "%DOCUMENTS%", "%PICTURES%", "%VIDEOS%", "%MUSIC%",
      "%DESKTOP%", "%DOWNLOADS%", "<user>", "<persona>" };
    if (text[at] != '%' && text[at] != '<') return 0;
    for (int w = 0; w < 9; ++w)
    {
      int k = 0;
      while (Words[w][k] && at + k < len && text[at + k] == Words[w][k]) ++k;
      if (!Words[w][k]) return k;
    }
    return 0;
  }
  // A separator at text[at]: '\', '/', a percent-encoded one (%5C, %2F, %255C, %252F) or JSON's \u005c / \u002f; its
  // length, 0 none. (Not DBCS-aware on purpose: a 0x5C taken for a separator can only make a match more likely; the
  // places where that would end a name too soon go by SegmentEnd.)
  inline int SepAt(const char* text, int len, int at)
  {
    if (at >= len) return 0;
    char c = text[at];
    if (c == '\\' && at + 5 < len && text[at + 1] == 'u' && text[at + 2] == '0' && text[at + 3] == '0' &&
        ((text[at + 4] == '5' && LowerA(text[at + 5]) == 'c') || (text[at + 4] == '2' && LowerA(text[at + 5]) == 'f')))
      return 6;
    if (PathSep(c)) return 1;
    if (c == '%')
    {
      int n = 1;
      unsigned char b = ByteAt(text, len, at, &n);
      if (n > 1 && (b == '\\' || b == '/')) return n;
    }
    return 0;
  }
  // A run of separators from at (a doubled one in a C- or JSON-escaped path, "//" in a URL): its length, 0 none
  inline int SepRunAt(const char* text, int len, int at)
  {
    int n = 0, k = 0;
    while ((k = SepAt(text, len, at + n)) > 0) n += k;
    return n;
  }
  // A byte no path segment holds (it ends one, as a separator does): a control byte, or one a file name can't have
  inline bool SegmentStop(char c)
  {
    return (unsigned char)c < 0x20 || c == '"' || c == '<' || c == '>' || c == '|' || c == '?' || c == '*' || c == ':';
  }
  // A byte that can go on a name: an ASCII letter or digit, '_', '-', or any byte of a UTF-8 sequence
  inline bool NameByte(char c)
  {
    unsigned char u = (unsigned char)c;
    return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || u == '_' || u == '-' || u >= 0x80;
  }
  // Where a "\Users\<name>" name ends (besides a separator): a byte no segment holds but '?' (an ANSI text writes a
  // letter it has no code for as '?', and the name goes on), or ',' / ';' (no Windows account name holds them; a space,
  // an apostrophe or a parenthesis can be in one, so they don't end it)
  inline bool UsersNameStop(char c) { return (SegmentStop(c) && c != '?') || c == ',' || c == ';'; }
  // Where a name segment from s ends (the \Users\ and parent rules): a separator or a UsersNameStop byte. In a DBCS
  // code page's text a character's trail byte never ends it (the third round's nit b: a 0x5C trail byte isn't a
  // separator): the bytes are read as that code page's characters from s (a segment starts after a separator, an
  // ASCII byte: a character's start). In a UTF-8 text, or one the guess reads wrong, a name can only come out longer.
  inline int SegmentEnd(const char* text, int len, int s)
  {
    int e = s, next = s;
    for (; e < len; ++e)
    {
      if (e != next) continue;                     // (a trail byte)
      if (SepAt(text, len, e) || UsersNameStop(text[e])) break;
      next = e + (g_Lead[(unsigned char)text[e]] ? 2 : 1);
    }
    return e;
  }
  // text[at, at + n) replaced by what (whatLen bytes), the bytes after it moved; the end cut at cap (*cut then).
  // Returns the new length.
  int ReplaceAt(char* text, int len, int cap, int at, int n, const char* what, int whatLen, bool* cut)
  {
    int newLen = len - n + whatLen;
    if (newLen > cap) { newLen = cap; *cut = true; }
    int tail = newLen - (at + whatLen);          // the bytes after it that still fit
    if (tail > 0) memmove(text + at + whatLen, text + at + n, (size_t)tail);
    int put = at + whatLen > cap ? cap - at : whatLen;
    if (put > 0) memmove(text + at, what, (size_t)put);
    return newLen;
  }
  // How far the spelling s (sLen bytes) runs in text from at: each of its separators matches a run of them, its other
  // bytes one each (ByteMatch: as they are, else '+' for a space or %XX decoded; any ASCII case). Returns where that
  // ends in text; *k how much of s matched (sLen: all)
  int SpellAt(const char* text, int len, int at, const char* s, int sLen, int* k)
  {
    int t = at;
    *k = 0;
    while (*k < sLen && t < len)
    {
      if (PathSep(s[*k]))
      {
        int run = SepRunAt(text, len, t);
        if (!run) return t;
        t += run;
        while (*k < sLen && PathSep(s[*k])) ++*k;
        continue;
      }
      int n = ByteMatch(text, len, t, s[*k], s[*k]);
      if (!n) return t;
      t += n;
      ++*k;
    }
    return t;
  }
  // The bytes of text from at that are the path p: all of it, then a separator, a byte no segment holds or the text's
  // end (not "C:\Users\bobby" for "C:\Users\bob"), and when loose (a path outside "\Users\") also any byte that can't go
  // on a name (a space, '.', ',', an apostrophe); or, at the text's end, a cut one past its CutAfter. 0: not there.
  int PathAt(const char* text, int len, int at, const MaskPath& p, bool loose)
  {
    if (!p.Len) return 0;
    int k = 0, t = SpellAt(text, len, at, p.Text, p.Len, &k);
    if (k == p.Len)
      return t == len || SepAt(text, len, t) || SegmentStop(text[t]) || (loose && !NameByte(text[t])) ? t - at : 0;
    return t == len && k > p.CutAfter + 1 ? t - at : 0;
  }
  // The segment after the path p and a run of separators (a loose profile's parent: the third round's item 3, so
  // another account's folder there, the account's own with '_', a digit, '-' or more after its name, its 8.3 name or
  // its name in another case are masked as \Users\'s are): *from, its length; 0 none (or "<user>" already)
  int AfterPathSegmentAt(const char* text, int len, int at, const MaskPath& p, int* from)
  {
    if (!p.Len) return 0;
    int k = 0, t = SpellAt(text, len, at, p.Text, p.Len, &k);
    if (k != p.Len) return 0;
    int r = SepRunAt(text, len, t);
    if (!r) return 0;
    int s = t + r, e = SegmentEnd(text, len, s);
    if (e == s) return 0;
    *from = s;
    return e - s;
  }
  // "\Users\" or "\Documents and Settings\" (Windows XP's, a junction since) at at (run: the separators at at; any
  // case, %XX decoded), or with no separator before it "C:Users\" (drive-relative), or "Users\" at the text's start or
  // after a byte no name holds ("Folder=Users\<name>", "in Users\<name>": the fourth round's nit): the name after it
  // (*from, its length; 0 none, or "<user>" already), up to SegmentEnd
  int UsersSegmentAt(const char* text, int len, int at, int run, int* from)
  {
    static const char* const Words[2] = { "users", "documents and settings" };
    static const int WordLens[2] = { 5, 22 };
    int u = at + run;
    if (!run)
    {
      if (at + 1 < len && text[at + 1] == ':' && LetterA(text[at])) u = at + 2;
      else if (!NameByte(text[at])) u = at + 1;
      else if (at) return 0;
    }
    for (int i = 0; i < 2; ++i)
    {
      int k = 0, w = SpellAt(text, len, u, Words[i], WordLens[i], &k);
      if (k != WordLens[i]) continue;
      int r = SepRunAt(text, len, w);
      if (!r) continue;
      int s = w + r, e = SegmentEnd(text, len, s);
      if (e == s) continue;
      *from = s;
      return e - s;
    }
    return 0;
  }
  // A mark a path or a file name goes on with at text[t] (t < len), after a short name as a word: a separator, a byte
  // no segment holds (':', '"', a line end ...), '_', '-', a digit, a %XX, or '.' and then a letter or a digit (an
  // extension: "<name>.png"); not a space, ',', an apostrophe or a '.' that ends a sentence
  inline bool PathMarkAt(const char* text, int len, int t)
  {
    char c = text[t];
    if (SepAt(text, len, t) || SegmentStop(c) || c == '_' || c == '-' || (c >= '0' && c <= '9')) return true;
    if (c == '%') return t + 2 < len && HexOf(text[t + 1]) >= 0 && HexOf(text[t + 2]) >= 0;
    return c == '.' && t + 1 < len && (LetterA(text[t + 1]) || (text[t + 1] >= '0' && text[t + 1] <= '9'));
  }
  // One of the account's names (g_Name: the folder's name, its part before a '.', the Windows user name, the folder's
  // 8.3 name; the third round's item 4 and the fourth round's items 5 and 6) from at. As a path segment (a Documents
  // folder moved off the profile, a home share, a folder named after the account anywhere): after a run of separators,
  // after a byte no segment holds, or at the text's start; then all of it (ByteMatch: any case, %XX decoded) and a
  // byte that can't go on a name, or the end; or cut at the text's end after 3 of its bytes (all of a shorter one).
  // Also as a word, from the byte after any that isn't a WordByte ("save E:\<name>_old", "\\<NAME>-PC",
  // "VoiceFolder=<name>\takes", "D:\a;<name>\b", "<name>_hook.dll", an image named after the account): a name of
  // NameWordMin bytes or more ends at any byte that isn't a WordByte ('_', '-' and a digit too: "<name>2" is masked,
  // "<name>s" isn't), as a path segment of it does, and at the text's end; a shorter one (the Windows defaults "User",
  // "Owner" and "admin" among them, and ordinary short words) only before a PathMarkAt mark, so "say <name> here" and
  // "<name>'s" stay as they are. A word cut at the text's end, or a short one whole at it, only where the text was cut
  // there (endCut). *from, its length; 0 none
  int NameSegmentAt(const char* text, int len, int at, int run, bool endCut, int* from)
  {
    if (!g_NameCount) return 0;
    int seg = -1, word = -1;                       // where a segment, and a word, can start (-1: not here)
    if (run) seg = word = at + run;
    else
    {
      if (SegmentStop(text[at])) seg = at + 1;
      else if (!at) seg = 0;
      if (!WordByte(text[at])) word = at + 1;
      else if (!at) word = 0;
    }
    for (int i = 0; i < g_NameCount; ++i)
    {
      const MaskName& m = g_Name[i];
      bool asWord = m.Len >= NameWordMin;
      for (int pass = 0; pass < 2; ++pass)
      {
        int s = pass ? word : seg;
        if (s < 0 || (pass && asWord && s == seg)) continue;   // (a long name's word end is its segment end too)
        int k = 0, t = s;
        while (k < m.Len && t < len)
        {
          int n = ByteMatch(text, len, t, m.Lo[k], m.Up[k]);
          if (!n) break;
          t += n;
          ++k;
        }
        bool whole = false;
        if (k == m.Len && !pass) whole = t == len || (asWord ? !WordByte(text[t]) : !NameByte(text[t]));
        else if (k == m.Len && asWord) whole = t == len || !WordByte(text[t]);
        else if (k == m.Len) whole = t == len ? endCut : PathMarkAt(text, len, t);
        bool cutEnd = k < m.Len && t == len && k >= (m.Len < 3 ? m.Len : 3) && (!pass || endCut);
        if (whole || cutEnd)
        {
          *from = s;
          return t - s;
        }
      }
    }
    return 0;
  }
  // A persona name at at, anywhere in a text (ByteMatch: any ASCII case, %XX decoded): the longest of the published
  // ones that is there (the fourth round's item 4: "Kestrava" learned before "Kestrava_X9q" masked only the first's
  // bytes), whole, or where the text's end is a cut (endCut) 3 or more of its first bytes up to there (items 1 and 4:
  // a String cut at MsgTextMost, a CT.log line at CtLineMost, a text a mask grew past cap). Its length in the text, 0
  // none
  int PersonaAt(const char* text, int len, int at, bool endCut)
  {
    int count = g_PersonaClaimed.load(std::memory_order_acquire);
    if (count > PersonaSlots) count = PersonaSlots;
    int best = 0;
    for (int i = 0; i < count; ++i)
    {
      const PersonaSlot& p = g_Personas[i];
      if (p.State.load(std::memory_order_acquire) != 2) continue;
      int k = 0, t = at;
      while (k < p.Len && t < len)
      {
        int n = ByteMatch(text, len, t, p.Lo[k], p.Lo[k]);
        if (!n) break;
        t += n;
        ++k;
      }
      bool whole = k == p.Len;
      bool cutEnd = !whole && endCut && t == len && k >= (p.Len < 3 ? p.Len : 3);
      if ((whole || cutEnd) && t - at > best) best = t - at;
    }
    return best;
  }
  // A mask's match: text[From, From + Len) is to be What
  struct MaskHit { int From, Len; const char* What; int WhatLen; };
  // The first rule that matches at text[at] (the order above). run: SepRunAt there. inside: at lies inside a run of
  // separators whose first byte matched nothing; then only what can start there and not at the run's start is tried
  // (a path that starts with a drive letter inside "%5C" or "\u005c", "C:Users", a persona): a rule that starts with
  // the run takes all of it from any of its separators, so it would have matched at the run's start (the third round's
  // nit a: MaskProfileIn then goes past the run in one step, not by re-reading it at each byte)
  bool MaskAt(const char* text, int len, int at, int run, bool inside, bool endCut, MaskHit* h)
  {
    bool sep = PathSep(text[at]);
    int from = 0, n = 0;
    if (!(inside && sep))
    {
      for (int s = 0; s < 2; ++s)
        if (!(inside && PathSep(g_Profile[s].Text[0])) && (n = PathAt(text, len, at, g_Profile[s], g_ProfileLoose)) > 0)
        {
          *h = { at, n, "%USERPROFILE%", 13 };
          return true;
        }
      for (int f = 0; f < g_KnownCount; ++f)
        for (int s = 0; s < 2; ++s)
          if (!(inside && PathSep(g_Known[f][s].Text[0])) && (n = PathAt(text, len, at, g_Known[f][s], true)) > 0)
          {
            *h = { at, n, g_KnownWhat[f], Len(g_KnownWhat[f], 16) };
            return true;
          }
      for (int s = 0; s < 2; ++s)
        if (!(inside && PathSep(g_ProfParent[s].Text[0])) &&
            (n = AfterPathSegmentAt(text, len, at, g_ProfParent[s], &from)) > 0)
        {
          *h = { from, n, "<user>", 6 };
          return true;
        }
      if ((n = UsersSegmentAt(text, len, at, inside ? 0 : run, &from)) > 0)
      {
        *h = { from, n, "<user>", 6 };
        return true;
      }
    }
    // Rules 5 and 6 (the fourth round): the account's name, unless a persona from here runs at least as far as it, or
    // one from the name's own start further ("<name>99" as a persona: its "99" stays otherwise)
    int pn = PersonaAt(text, len, at, endCut);
    if (!inside && (n = NameSegmentAt(text, len, at, run, endCut, &from)) > 0)
    {
      int pf = from > at ? PersonaAt(text, len, from, endCut) : 0;
      if (pn && at + pn >= from + n) *h = { at, pn, "<persona>", 9 };
      else if (pf > n) *h = { from, pf, "<persona>", 9 };
      else *h = { from, n, "<user>", 6 };
      return true;
    }
    if (pn > 0)
    {
      *h = { at, pn, "<persona>", 9 };
      return true;
    }
    return false;
  }
  // The next match from at (MaskAt there, else inside the run of separators there), *next where to look on when there
  // is none (past that run, or past a mask's own text there)
  bool NextMask(const char* text, int len, int at, bool endCut, MaskHit* h, int* next)
  {
    int placeholder = PlaceholderAt(text, len, at);
    if (placeholder)
    {
      *next = at + placeholder;
      return false;
    }
    int run = SepRunAt(text, len, at);
    if (MaskAt(text, len, at, run, false, endCut, h)) return true;
    for (int j = at + 1; j < at + run; ++j)
      if (MaskAt(text, len, j, 0, true, endCut, h)) return true;
    *next = at + (run > 1 ? run : 1);
    return false;
  }
  // endCut: the text's end is a cut (its producer stopped it there: MsgTextMost, CtLineMost, TextMost, a fault); once
  // a mask grows the text past cap, its end is one too
  int MaskProfileIn(char* text, int len, int cap, bool* cut, bool endCut)
  {
    if (!text || len <= 0 || cap <= 0) return len > 0 ? len : 0;
    bool shortened = false;
    if (len > cap) { len = cap; shortened = true; }
    for (int i = 0; i < len;)
    {
      MaskHit h;
      int next = i + 1;
      if (NextMask(text, len, i, endCut || shortened, &h, &next))
      {
        len = ReplaceAt(text, len, cap, h.From, h.Len, h.What, h.WhatLen, &shortened);
        i = h.From + h.WhatLen;                    // (past it)
      }
      else
        i = next;
    }
    if (shortened) *cut = true;
    return len;
  }
  // The crash path's mask (the third round's nit c): text[0, len) read only, its masked bytes given to put in order
  // (MaskProfileIn's result with no cap) until put.Done(). No buffer: CrashLine writes each part straight into its slot.
  // Returns whether all of the text was read (false: put was done first)
  template <class Put> bool MaskStream(const char* text, int len, bool endCut, Put& put)
  {
    int i = 0;
    while (i < len && !put.Done())
    {
      MaskHit h;
      int next = i + 1;
      if (NextMask(text, len, i, endCut, &h, &next))
      {
        put(text + i, h.From - i);
        put(h.What, h.WhatLen);
        i = h.From + h.Len;
      }
      else
      {
        put(text + i, next - i);
        i = next;
      }
    }
    return i >= len;
  }
  // MaskStream's put for the crash path: of the masked bytes, those in [Lo, Hi) into Out (Out[0] is byte Lo), every one
  // counted in At, those under HashEnd hashed (FNV-1a, as Fnv); done once At reaches Stop, Cut set when a byte past it
  // was given (left out)
  const int CrashMost = 20000;             // a [CRASH] line's masked bytes kept
  const int CrashReadMost = 16384;         // a [CRASH] line's text read (a longer one is cut there)
  struct CrashWindow
  {
    char* Out;
    int Lo, Hi, At, HashEnd, Stop;
    unsigned __int64 Hash;
    bool Cut;
    bool Done() const { return At >= Stop; }
    void operator()(const char* b, int n)
    {
      for (int i = 0; i < n; ++i, ++At)
      {
        if (At >= Stop) { Cut = true; return; }
        if (Out && At >= Lo && At < Hi) Out[At - Lo] = b[i];
        if (At < HashEnd) { Hash ^= (unsigned char)b[i]; Hash *= 1099511628211ull; }
      }
    }
  };
  // A whole text (config.ini's, kept with its 0) masked in its buffer of cap + 1 bytes
  void MaskProfileZ(char* text, int cap, bool endCut = false)
  {
    bool cut = false;
    int len = MaskProfileIn(text, Len(text, cap), cap, &cut, endCut);
    text[len] = 0;
  }
  // The writer's mask of a record's own text (a Note's or a Fields' string, the level's and the missions' names it
  // keeps: the fourth round's item 7), into the writer's buffer: only the thread holding the token formats (the writer,
  // or the crash or exit path), one line at a time. endCut: the producer cut it (TextMost, a field's room, a fault).
  // *n its masked length; *cut set when the mask had to cut it (400 bytes, a Fields string's most, grow 6 times at most
  // and fit)
  const int WriterMaskMost = 4096;
  char g_WriterMask[WriterMaskMost + 1];
  const char* WriterMasked(const char* s, int len, bool endCut, int* n, bool* cut)
  {
    if (len < 0) len = 0;
    if (len > WriterMaskMost) { len = WriterMaskMost; *cut = true; }
    if (len > 0) memcpy(g_WriterMask, s, (size_t)len);
    *n = MaskProfileIn(g_WriterMask, len, WriterMaskMost, cut, endCut);
    return g_WriterMask;
  }
  // A record's text masked (WriterMasked) into one of the writer's caches of size bytes (g_Level, a mission's name),
  // cut to fit only after its mask (a cut can then only shorten a mask's own text, never leave a piece of a name)
  void CopyMasked(char* out, int size, const char* s, int len, bool endCut)
  {
    int n = 0;
    bool cut = false;
    const char* m = WriterMasked(s, len, endCut, &n, &cut);
    CopyZ(out, size, m, n);
  }

  // The header's modules (the privacy review's item 1): a module's file name and where it is, not its folders (a
  // module can sit in any folder, one named after the person among them, which no mask can tell)
  inline wchar_t LowerW(wchar_t c) { return c >= L'A' && c <= L'Z' ? (wchar_t)(c + 32) : c; }
  inline bool PathSepW(wchar_t c) { return c == L'\\' || c == L'/'; }
  // dir names no folder, or a drive's or a share's root ("", "C:", "\\?\C:", "\", "C:\", "\\server\share"): no path
  // counts as inside it (the third privacy round's item 1: a game at "C:\" made every folder of its drive the game's,
  // so the header wrote "Users\<name>\..." as the log's folder)
  bool RootOrNoneW(const wchar_t* dir)
  {
    int n = 0;
    while (dir[n]) ++n;
    if (n <= 2 || dir[n - 1] == L':' || PathSepW(dir[n - 1])) return true;
    if (!PathSepW(dir[0]) || !PathSepW(dir[1])) return false;
    int at = 2;
    if ((dir[2] == L'?' || dir[2] == L'.') && PathSepW(dir[3]))
    {
      if (LowerW(dir[4]) != L'u' || LowerW(dir[5]) != L'n' || LowerW(dir[6]) != L'c' || !PathSepW(dir[7]))
        return false;                              // ("\\?\C:\x": a drive's folder; its root ends in ':', above)
      at = 8;
    }
    int seps = 0;                                  // "\\server\share": no separator after the share's name
    for (int i = at; i < n; ++i)
      if (PathSepW(dir[i])) ++seps;
    return seps <= 1;
  }
  // path is dir, or inside it when inside (any case, either separator; dir has no trailing separator)
  bool SameOrInW(const wchar_t* path, const wchar_t* dir, bool inside)
  {
    int k = 0;
    for (; dir[k]; ++k)
    {
      wchar_t a = path[k], b = dir[k];
      if (!a || (LowerW(a) != LowerW(b) && !(PathSepW(a) && PathSepW(b)))) return false;
    }
    return inside ? PathSepW(path[k]) : !path[k] || PathSepW(path[k]);
  }
  // path is inside dir (any case, either separator; dir has no trailing separator; a root or "" is no folder)
  bool InFolderW(const wchar_t* path, const wchar_t* dir)
  {
    return !RootOrNoneW(dir) && SameOrInW(path, dir, true);
  }
  bool InUsersW(const wchar_t* path)
  {
    static const wchar_t Users[] = L"\\users\\";
    for (int i = 0; path[i]; ++i)
    {
      int k = 0;
      while (k < 7 && path[i + k] && (LowerW(path[i + k]) == Users[k] || (PathSepW(path[i + k]) && PathSepW(Users[k]))))
        ++k;
      if (k == 7 && path[i + 7] && !PathSepW(path[i + 7])) return true;
    }
    return false;
  }
  const char* ModuleClassIn(const wchar_t* path, const wchar_t* gameDir)
  {
    if (InFolderW(path, gameDir)) return "game";
    for (int i = 0; i < 3; ++i)
      if (InFolderW(path, g_ProgramFilesW[i])) return "program_files";
    if (InFolderW(path, g_ProgramDataW)) return "program_data";
    if (InFolderW(path, g_ProfileW) || InUsersW(path)) return "profile";
    return "other";
  }
  const char* ModuleClass(const wchar_t* path) { return ModuleClassIn(path, g_GameDirW); }
  // The game's folder (the exe's) from its path: up to its last separator ("" none)
  void GameDirOf(const wchar_t* exe, wchar_t* out)
  {
    out[0] = 0;
    WCat(out, MAX_PATH, exe);
    int n = 0, sep = -1;
    while (out[n]) { if (PathSepW(out[n])) sep = n; ++n; }
    out[sep > 0 ? sep : 0] = 0;
  }
  // A folder from the environment (Init only), its trailing separators left out; "" when it's not set or too long
  void EnvFolder(const wchar_t* name, wchar_t* out)
  {
    DWORD n = GetEnvironmentVariableW(name, out, MAX_PATH);
    if (!n || n >= MAX_PATH) { out[0] = 0; return; }
    while (n > 0 && PathSepW(out[n - 1])) out[--n] = 0;
  }
  // A path's file name (after its last separator), as UTF-8
  void FileNameUtf8(char* out, int size, const wchar_t* path)
  {
    int name = 0;
    for (int c = 0; path[c]; ++c)
      if (PathSepW(path[c])) name = c + 1;
    ToUtf8(out, size, path + name);
  }
  // The header's "folder" (the third privacy round's item 1): "Cinematic Tools\Playthrough" when the log's folder is
  // exactly that under the game's folder (any case, either separator), else the folder's own name alone; never more of
  // its path
  void HeaderFolderOf(const wchar_t* folder, const wchar_t* gameDir, char* out, int size)
  {
    static const wchar_t Rel[] = L"cinematic tools\\playthrough";
    if (InFolderW(folder, gameDir))
    {
      int at = 0;
      while (gameDir[at]) ++at;
      while (PathSepW(folder[at])) ++at;
      int k = 0;
      while (Rel[k] && (LowerW(folder[at + k]) == Rel[k] || (PathSepW(folder[at + k]) && PathSepW(Rel[k])))) ++k;
      int end = at + k;
      while (PathSepW(folder[end])) ++end;
      if (!Rel[k] && !folder[end])
      {
        CopyZ(out, size, "Cinematic Tools\\Playthrough", 27);
        return;
      }
    }
    FileNameUtf8(out, size, folder);
  }

  // ---- The masks' tables (Init, before g_On; and the harness's mask cases)
  // A path's two spellings (w, n characters; cutW: the character index its cut one at a text's end has to reach past):
  // UTF-8 into out[0], the ANSI code page's into out[1] (Len 0 when it is the same bytes); each the wide string's own
  // conversion, so a DBCS code page's separator index is right (the third round's nit b)
  void SetPath(MaskPath* out, const wchar_t* w, int n, int cutW)
  {
    const UINT pages[2] = { CP_UTF8, CP_ACP };
    for (int s = 0; s < 2; ++s)
    {
      MaskPath& p = out[s];
      p.Len = p.CutAfter = 0;
      p.Text[0] = 0;
      if (n <= 0) continue;
      int len = WideCharToMultiByte(pages[s], 0, w, n, p.Text, (int)sizeof(p.Text) - 1, nullptr, nullptr);
      if (len <= 0) { p.Text[0] = 0; continue; }
      p.Text[len] = 0;
      p.Len = len;
      p.CutAfter = cutW > 0 ? WideCharToMultiByte(pages[s], 0, w, cutW, nullptr, 0, nullptr, nullptr) : 0;
    }
    if (out[1].Len == out[0].Len && StartsWith(out[1].Text, out[1].Len, out[0].Text))
    {
      out[1].Len = 0;                              // (the same bytes: one is enough)
      out[1].Text[0] = 0;
    }
  }
  // One spelling of the account's folder name: lo and up (len bytes each), unless it is there already
  void AddName(const char* lo, const char* up, int len)
  {
    if (len <= 0 || g_NameCount >= (int)(sizeof(g_Name) / sizeof(g_Name[0]))) return;
    for (int i = 0; i < g_NameCount; ++i)
    {
      bool same = g_Name[i].Len == len;
      for (int k = 0; same && k < len; ++k) same = g_Name[i].Lo[k] == lo[k] && g_Name[i].Up[k] == up[k];
      if (same) return;
    }
    MaskName& m = g_Name[g_NameCount++];
    for (int k = 0; k < len; ++k) { m.Lo[k] = lo[k]; m.Up[k] = up[k]; }
    m.Len = len;
  }
  // One of the account's names (w, n characters) into g_Name: its lower and upper case (LCMapStringEx, the invariant
  // locale: a non-ASCII name in another case too) in UTF-8 and in the ANSI code page, one spelling where the two have
  // one length (each byte matches either), else each case and the name as it is on their own (AddName leaves out a
  // spelling that is there already)
  void AddNameW(const wchar_t* w, int n)
  {
    if (n <= 0 || n >= MAX_PATH) return;
    wchar_t lw[MAX_PATH], uw[MAX_PATH];
    int nl = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, w, n, lw, MAX_PATH, nullptr, nullptr, 0);
    int nu = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, w, n, uw, MAX_PATH, nullptr, nullptr, 0);
    const UINT pages[2] = { CP_UTF8, CP_ACP };
    for (int s = 0; s < 2; ++s)
    {
      char lo[MAX_PATH * 3], up[MAX_PATH * 3], as[MAX_PATH * 3];
      int ll = nl > 0 ? WideCharToMultiByte(pages[s], 0, lw, nl, lo, (int)sizeof(lo), nullptr, nullptr) : 0;
      int lu = nu > 0 ? WideCharToMultiByte(pages[s], 0, uw, nu, up, (int)sizeof(up), nullptr, nullptr) : 0;
      int la = WideCharToMultiByte(pages[s], 0, w, n, as, (int)sizeof(as), nullptr, nullptr);
      bool covered = false;
      if (ll > 0 && ll == lu)
      {
        AddName(lo, up, ll);
        covered = la == ll;
        for (int k = 0; covered && k < la; ++k) covered = as[k] == lo[k] || as[k] == up[k];
      }
      else
      {
        AddName(lo, lo, ll);
        AddName(up, up, lu);
      }
      if (!covered) AddName(as, as, la);
    }
  }
  // The root's end of a folder (the character index of the separator after "C:", "\\?\C:", "\\server\share" or
  // "\\?\UNC\server\share"), 0 none: a known folder's cut one at a text's end is masked once it is past its root
  int RootEndW(const wchar_t* w)
  {
    int at = 0;
    bool unc = false;
    if (PathSepW(w[0]) && PathSepW(w[1]))
    {
      if ((w[2] == L'?' || w[2] == L'.') && PathSepW(w[3]))
      {
        at = 4;
        if (LowerW(w[4]) == L'u' && LowerW(w[5]) == L'n' && LowerW(w[6]) == L'c' && PathSepW(w[7])) { at = 8; unc = true; }
      }
      else { at = 2; unc = true; }
    }
    if (!unc) return w[at] && w[at + 1] == L':' && PathSepW(w[at + 2]) ? at + 2 : 0;
    int seps = 0;
    for (int i = at; w[i]; ++i)
      if (PathSepW(w[i]) && ++seps == 2) return i;
    return 0;
  }
  // g_Known from g_KnownW (the third round's item 4): each one set, not a root, and not the profile the masks were
  // made from or inside it (that mask covers it), as "%DOCUMENTS%" ... "%DOWNLOADS%"
  void SetKnownMasks()
  {
    static const char* const What[KnownMost] = { "%DOCUMENTS%", "%PICTURES%", "%VIDEOS%", "%MUSIC%", "%DESKTOP%",
      "%DOWNLOADS%" };
    g_KnownCount = 0;
    for (int i = 0; i < KnownMost; ++i)
    {
      const wchar_t* w = g_KnownW[i];
      int n = 0;
      while (w[n]) ++n;
      if (!n || RootOrNoneW(w) || (g_MaskProfileW[0] && SameOrInW(w, g_MaskProfileW, false)))
        continue;
      SetPath(g_Known[g_KnownCount], w, n, RootEndW(w));
      if (!g_Known[g_KnownCount][0].Len && !g_Known[g_KnownCount][1].Len) continue;
      g_KnownWhat[g_KnownCount] = What[i];
      ++g_KnownCount;
    }
  }
  // MaskProfile's tables from a profile folder: its two spellings and g_ProfileLoose (its parent folder isn't
  // "Users"); for a loose one its parent folder's spellings (not a drive's root: "D:\<name>" has none); its last
  // segment, the account's folder name, and that name's part before its last '.' (a folder Windows named
  // "<name>.<DOMAIN>" or "<name>.000"), the Windows user name (user) and the folder's 8.3 name (shortLeaf) as g_Name
  // (the fourth round's item 6 and nit: either can differ from the folder's name); and the known folders again (the
  // ones outside this profile). A profile that is a drive's root or has no name after its last separator isn't used
  // (the "\Users\<name>" mask still is, and user and shortLeaf are).
  void SetProfile(const wchar_t* profile, const wchar_t* user, const wchar_t* shortLeaf)
  {
    SetPath(g_Profile, L"", 0, 0);
    SetPath(g_ProfParent, L"", 0, 0);
    g_NameCount = 0;
    g_ProfileLoose = false;
    g_MaskProfileW[0] = 0;
    int n = 0, sep = -1, parent = -1;
    while (profile[n])
    {
      if (PathSepW(profile[n])) { parent = sep; sep = n; }
      ++n;
    }
    if (sep >= 2 && sep < n - 1 && n < MAX_PATH)
    {
      WCat(g_MaskProfileW, MAX_PATH, profile);
      bool users = sep - parent - 1 == 5;
      for (int c = 0; users && c < 5; ++c)
        users = LowerW(profile[parent + 1 + c]) == L"users"[c];
      g_ProfileLoose = !users;
      SetPath(g_Profile, profile, n, sep);
      int last = parent + 1, lastLen = sep - last;  // (the parent's own name)
      if (g_ProfileLoose && parent >= 0 && lastLen > 0 && profile[sep - 1] != L':' &&
          !(lastLen == 1 && (profile[last] == L'?' || profile[last] == L'.')))
        SetPath(g_ProfParent, profile, sep, 0);
      const wchar_t* leaf = profile + sep + 1;
      int leafLen = n - sep - 1, dot = -1;
      AddNameW(leaf, leafLen);
      for (int c = 0; c < leafLen; ++c)
        if (leaf[c] == L'.') dot = c;
      if (dot > 0) AddNameW(leaf, dot);
    }
    const wchar_t* more[2] = { user, shortLeaf };
    for (int i = 0; i < 2; ++i)
    {
      int m = 0;
      while (more[i] && more[i][m] && m < MAX_PATH) ++m;
      if (m > 0 && m < MAX_PATH) AddNameW(more[i], m);
    }
    SetKnownMasks();
  }
  // The account's known folders (Init: on the RunCT thread, not in DllMain, so shell32 and ole32 may be loaded; by
  // name, as Visuals/Thunder.cpp does: no link dependency). Their paths only, never checked on disk (KF_FLAG_DONT_VERIFY:
  // a folder redirected to a share isn't reached); one longer than MAX_PATH - 1 is left out.
  void ReadKnownFolders()
  {
    static const GUID Ids[KnownMost] = {
      { 0xFDD39AD0, 0x238F, 0x46AF, { 0xAD, 0xB4, 0x6C, 0x85, 0x48, 0x03, 0x69, 0xC7 } },   // FOLDERID_Documents
      { 0x33E28130, 0x4E1E, 0x4676, { 0x83, 0x5A, 0x98, 0x39, 0x5C, 0x3B, 0xC3, 0xBB } },   // FOLDERID_Pictures
      { 0x18989B1D, 0x99B5, 0x455B, { 0x84, 0x1C, 0xAB, 0x7C, 0x74, 0xE4, 0xDD, 0xFC } },   // FOLDERID_Videos
      { 0x4BD8D571, 0x6D19, 0x48D3, { 0xBE, 0x97, 0x42, 0x22, 0x20, 0x08, 0x0E, 0x43 } },   // FOLDERID_Music
      { 0xB4BFCC3A, 0xDB2C, 0x424C, { 0xB0, 0x29, 0x7F, 0xE9, 0x9A, 0x87, 0xC6, 0x41 } },   // FOLDERID_Desktop
      { 0x374DE290, 0x123F, 0x4565, { 0x91, 0x64, 0x39, 0xC4, 0x92, 0x5E, 0x46, 0x7B } } }; // FOLDERID_Downloads
    typedef HRESULT(__stdcall* tKnown)(const GUID&, DWORD, HANDLE, PWSTR*);
    typedef void(__stdcall* tFree)(void*);
    HMODULE shell = LoadLibraryW(L"shell32.dll"), ole = LoadLibraryW(L"ole32.dll");
    tKnown known = shell ? (tKnown)GetProcAddress(shell, "SHGetKnownFolderPath") : nullptr;
    tFree release = ole ? (tFree)GetProcAddress(ole, "CoTaskMemFree") : nullptr;
    for (int i = 0; i < KnownMost; ++i)
    {
      g_KnownRealW[i][0] = 0;
      PWSTR path = nullptr;
      if (known && SUCCEEDED(known(Ids[i], 0x00004000u, nullptr, &path)) && path)   // (KF_FLAG_DONT_VERIFY)
      {
        int n = 0;
        while (path[n] && n < MAX_PATH - 1) ++n;
        if (!path[n])
        {
          for (int c = 0; c <= n; ++c) g_KnownRealW[i][c] = path[c];
          while (n > 0 && PathSepW(g_KnownRealW[i][n - 1])) g_KnownRealW[i][--n] = 0;
        }
      }
      if (path && release) release(path);
      for (int c = 0; c < MAX_PATH; ++c) g_KnownW[i][c] = g_KnownRealW[i][c];
    }
  }
  // The ANSI code page's DBCS lead bytes (Init; the harness can take another code page's)
  void SetLeadBytes(UINT page)
  {
    for (int b = 0; b < 256; ++b) g_Lead[b] = IsDBCSLeadByteEx(page, (BYTE)b) != 0;
  }
  // A persona name from a private message's String (the listener, any game thread): into a free slot unless it is
  // there already (ASCII lower case). Atomics, fixed slots and byte loops only: nothing blocks, nothing is written.
  // One longer than PersonaMost is kept as its first PersonaMost bytes (counted cut); control bytes at its end (a line
  // end, a tab) are left off; one with a control byte left in it is no name (counted rejected: the fourth round's
  // nits); one shorter than PersonaMin, or with no slot left, is counted.
  void AddPersonaIn(const char* text, int n)
  {
    if (!text || n <= 0) return;
    if (n > PersonaMost)
    {
      n = PersonaMost;
      g_PersonaCut.fetch_add(1, std::memory_order_relaxed);
    }
    while (n > 0 && (unsigned char)text[n - 1] < 0x20) --n;
    char lo[PersonaMost];
    for (int i = 0; i < n; ++i)
    {
      if ((unsigned char)text[i] < 0x20)
      {
        g_PersonaRejected.fetch_add(1, std::memory_order_relaxed);
        return;
      }
      lo[i] = LowerA(text[i]);
    }
    if (n <= 0)
    {
      g_PersonaRejected.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    if (n < PersonaMin)
    {
      g_PersonaShort.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    int count = g_PersonaClaimed.load(std::memory_order_acquire);
    if (count > PersonaSlots) count = PersonaSlots;
    for (int i = 0; i < count; ++i)
    {
      const PersonaSlot& p = g_Personas[i];
      if (p.State.load(std::memory_order_acquire) != 2 || p.Len != n) continue;
      bool same = true;
      for (int k = 0; same && k < n; ++k) same = p.Lo[k] == lo[k];
      if (same) return;
    }
    int slot = count < PersonaSlots ? g_PersonaClaimed.fetch_add(1, std::memory_order_acq_rel) : PersonaSlots;
    if (slot >= PersonaSlots)
    {
      g_PersonaFull.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    PersonaSlot& p = g_Personas[slot];
    for (int k = 0; k < n; ++k) p.Lo[k] = lo[k];
    p.Len = n;
    p.State.store(2, std::memory_order_release);
  }
  int PersonasHeld()
  {
    int count = g_PersonaClaimed.load(std::memory_order_acquire), n = 0;
    if (count > PersonaSlots) count = PersonaSlots;
    for (int i = 0; i < count; ++i) n += g_Personas[i].State.load(std::memory_order_acquire) == 2;
    return n;
  }
  unsigned __int64 Fnv(unsigned __int64 h, const void* data, int size)
  {
    const unsigned char* p = (const unsigned char*)data;
    for (int i = 0; i < size; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
  }
  unsigned FloatBits(float f) { unsigned u; memcpy(&u, &f, 4); return u; }
  float BitsFloat(unsigned u) { float f; memcpy(&f, &u, 4); return f; }

  // A string from memory that may be bad: a byte loop (a fault ends it there), at most most bytes. trunc: 1 longer,
  // 2 cut by a fault. C-style (no objects): it has a __try.
  int CopyGuarded(char* out, const char* in, int most, unsigned char* trunc)
  {
    int n = 0;
    *trunc = 0;
    if (!in || most <= 0) return 0;
    __try
    {
      while (n < most && in[n]) { out[n] = in[n]; ++n; }
      if (n == most && in[n]) *trunc = 1;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      *trunc = 2;
    }
    return n;
  }
  int CopyBytesGuarded(unsigned char* out, const unsigned char* in, int size)
  {
    int n = 0;
    if (!in || size <= 0) return 0;
    __try
    {
      while (n < size) { out[n] = in[n]; ++n; }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return n;
  }

  // ---------------------------------------------------------------------------------------------------------------
  // The formatter (no C runtime, no heap). Out never writes past End.
  // ---------------------------------------------------------------------------------------------------------------
  struct Out { char* P; char* E; };
  inline void PC(Out& o, char c) { if (o.P < o.E) *o.P++ = c; }
  void PS(Out& o, const char* s) { if (s) while (*s && o.P < o.E) *o.P++ = *s++; }
  void PU(Out& o, unsigned __int64 v)
  {
    char t[24];
    int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) PC(o, t[--n]);
  }
  void PI(Out& o, __int64 v)
  {
    if (v < 0) { PC(o, '-'); PU(o, 0 - (unsigned __int64)v); }
    else PU(o, (unsigned __int64)v);
  }
  const char Hex[] = "0123456789ABCDEF";
  void PHexDigits(Out& o, unsigned __int64 v, int width)
  {
    char t[16];
    int n = 0;
    do { t[n++] = Hex[v & 15]; v >>= 4; } while (v && n < 16);
    while (n < width && n < 16) t[n++] = '0';
    while (n) PC(o, t[--n]);
  }
  void PX(Out& o, unsigned __int64 v, int width = 0)   // "0x..."
  {
    PS(o, "\"0x");
    PHexDigits(o, v, width);
    PC(o, '"');
  }
  void PBytes(Out& o, const unsigned char* p, int n)  // "<hex>"
  {
    PC(o, '"');
    for (int i = 0; i < n; ++i) { PC(o, Hex[p[i] >> 4]); PC(o, Hex[p[i] & 15]); }
    PC(o, '"');
  }
  void PF(Out& o, double v, int decimals)
  {
    if (v != v || v - v != 0) { PS(o, "null"); return; }
    if (v < 0) { PC(o, '-'); v = -v; }
    static const double Scales[7] = { 1, 10, 100, 1000, 10000, 100000, 1000000 };
    static const __int64 IScales[7] = { 1, 10, 100, 1000, 10000, 100000, 1000000 };
    if (decimals < 0) decimals = 0;
    if (decimals > 6) decimals = 6;
    if (v * Scales[decimals] >= 9.0e18)
    {
      int e = 0;
      while (v >= 10.0 && e < 400) { v /= 10.0; ++e; }
      __int64 m = (__int64)(v * 1000.0 + 0.5);
      PU(o, (unsigned __int64)(m / 1000));
      PC(o, '.');
      __int64 frac = m % 1000;
      PC(o, (char)('0' + frac / 100)); PC(o, (char)('0' + frac / 10 % 10)); PC(o, (char)('0' + frac % 10));
      PS(o, "e+");
      PU(o, (unsigned __int64)e);
      return;
    }
    __int64 whole = (__int64)(v * Scales[decimals] + 0.5);
    PU(o, (unsigned __int64)(whole / IScales[decimals]));
    if (decimals)
    {
      PC(o, '.');
      __int64 frac = whole % IScales[decimals];
      for (int d = decimals - 1; d >= 0; --d)
        PC(o, (char)('0' + frac / IScales[d] % 10));
    }
  }
  // A JSON string: control and non-ASCII bytes as \u00XX (6 bytes at most per byte)
  void PJ(Out& o, const char* s, int len)
  {
    PC(o, '"');
    for (int i = 0; i < len; ++i)
    {
      unsigned char c = (unsigned char)s[i];
      if (c == '"') PS(o, "\\\"");
      else if (c == '\\') PS(o, "\\\\");
      else if (c == '\n') PS(o, "\\n");
      else if (c == '\r') PS(o, "\\r");
      else if (c == '\t') PS(o, "\\t");
      else if (c < 0x20 || c >= 0x7F) { PS(o, "\\u00"); PC(o, Hex[c >> 4]); PC(o, Hex[c & 15]); }
      else PC(o, (char)c);
    }
    PC(o, '"');
  }
  void PJz(Out& o, const char* s, int most = 4096) { PJ(o, s ? s : "", Len(s, most)); }
  // t: seconds since the session start, 3 decimals
  void PT(Out& o, __int64 qpc)
  {
    __int64 ms = MsOf(qpc - g_Qpc0);
    PU(o, (unsigned __int64)(ms / 1000));
    PC(o, '.');
    __int64 f = ms % 1000;
    PC(o, (char)('0' + f / 100)); PC(o, (char)('0' + f / 10 % 10)); PC(o, (char)('0' + f % 10));
  }
  void P2(Out& o, unsigned v) { PC(o, (char)('0' + v / 10 % 10)); PC(o, (char)('0' + v % 10)); }
  // A local time (100 ns since 1601) as "HH:MM:SS.mmm"
  void PClock(Out& o, unsigned __int64 local100)
  {
    unsigned __int64 ms = local100 / 10000 % 86400000ull;
    P2(o, (unsigned)(ms / 3600000)); PC(o, ':');
    P2(o, (unsigned)(ms / 60000 % 60)); PC(o, ':');
    P2(o, (unsigned)(ms / 1000 % 60)); PC(o, '.');
    unsigned f = (unsigned)(ms % 1000);
    PC(o, (char)('0' + f / 100)); PC(o, (char)('0' + f / 10 % 10)); PC(o, (char)('0' + f % 10));
  }
  // ... as "YYYY-MM-DD HH:MM:SS.mmm"
  void PDate(Out& o, unsigned __int64 local100)
  {
    FILETIME ft;
    ft.dwLowDateTime = (DWORD)local100;
    ft.dwHighDateTime = (DWORD)(local100 >> 32);
    SYSTEMTIME st{};
    FileTimeToSystemTime(&ft, &st);
    PU(o, st.wYear); PC(o, '-'); P2(o, st.wMonth); PC(o, '-'); P2(o, st.wDay); PC(o, ' ');
    PClock(o, local100);
  }
  unsigned __int64 LocalNow100()
  {
    FILETIME utc, local;
    GetSystemTimeAsFileTime(&utc);
    FileTimeToLocalFileTime(&utc, &local);
    return ((unsigned __int64)local.dwHighDateTime << 32) | local.dwLowDateTime;
  }
  unsigned __int64 WallOf(__int64 qpc) { return g_Wall0 + Ticks100Of(qpc - g_Qpc0); }

  // A JSON object's keys
  struct D { Out* O; bool First; };
  void K(D& d, const char* key)
  {
    if (!d.First) PC(*d.O, ',');
    d.First = false;
    PC(*d.O, '"');
    PS(*d.O, key);
    PS(*d.O, "\":");
  }
  void KI_(D& d, const char* key, __int64 v) { K(d, key); PI(*d.O, v); }
  void KU(D& d, const char* key, unsigned __int64 v) { K(d, key); PU(*d.O, v); }
  void KX(D& d, const char* key, unsigned __int64 v, int width = 0) { K(d, key); PX(*d.O, v, width); }
  void KB(D& d, const char* key, bool v) { K(d, key); PS(*d.O, v ? "true" : "false"); }
  void KF(D& d, const char* key, double v, int decimals) { K(d, key); PF(*d.O, v, decimals); }
  void KS(D& d, const char* key, const char* s, int len) { K(d, key); PJ(*d.O, s, len); }
  void KZ(D& d, const char* key, const char* s) { K(d, key); PJz(*d.O, s); }
  void KT(D& d, const char* key, __int64 qpc) { K(d, key); PT(*d.O, qpc); }
  void Open(D& d, const char* key, char brace) { K(d, key); PC(*d.O, brace); d.First = true; }
  void Close(D& d, char brace) { PC(*d.O, brace); d.First = false; }

  // ---------------------------------------------------------------------------------------------------------------
  // SHA-256 (our own: no BCrypt, so nothing is loaded on the writer)
  // ---------------------------------------------------------------------------------------------------------------
  struct Sha256 { unsigned H[8]; unsigned char Block[64]; unsigned __int64 Bytes; int Used; };
  const unsigned ShaK[64] =
  {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
  };
  inline unsigned Rotr(unsigned x, int n) { return (x >> n) | (x << (32 - n)); }
  void ShaInit(Sha256& s)
  {
    static const unsigned H0[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    for (int i = 0; i < 8; ++i) s.H[i] = H0[i];
    s.Bytes = 0;
    s.Used = 0;
  }
  void ShaBlock(Sha256& s, const unsigned char* p)
  {
    unsigned w[64];
    for (int i = 0; i < 16; ++i)
      w[i] = ((unsigned)p[i * 4] << 24) | ((unsigned)p[i * 4 + 1] << 16) | ((unsigned)p[i * 4 + 2] << 8) | p[i * 4 + 3];
    for (int i = 16; i < 64; ++i)
    {
      unsigned s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      unsigned s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    unsigned a = s.H[0], b = s.H[1], c = s.H[2], d = s.H[3], e = s.H[4], f = s.H[5], g = s.H[6], h = s.H[7];
    for (int i = 0; i < 64; ++i)
    {
      unsigned S1 = Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25);
      unsigned ch = (e & f) ^ (~e & g);
      unsigned t1 = h + S1 + ch + ShaK[i] + w[i];
      unsigned S0 = Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22);
      unsigned mj = (a & b) ^ (a & c) ^ (b & c);
      unsigned t2 = S0 + mj;
      h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s.H[0] += a; s.H[1] += b; s.H[2] += c; s.H[3] += d; s.H[4] += e; s.H[5] += f; s.H[6] += g; s.H[7] += h;
  }
  void ShaAdd(Sha256& s, const unsigned char* p, size_t n)
  {
    s.Bytes += n;
    while (n)
    {
      if (s.Used == 0 && n >= 64) { ShaBlock(s, p); p += 64; n -= 64; continue; }
      size_t take = 64 - (size_t)s.Used;
      if (take > n) take = n;
      memcpy(s.Block + s.Used, p, take);
      s.Used += (int)take; p += take; n -= take;
      if (s.Used == 64) { ShaBlock(s, s.Block); s.Used = 0; }
    }
  }
  void ShaEnd(Sha256& s, unsigned char out[32])
  {
    unsigned __int64 bits = s.Bytes * 8;
    unsigned char pad = 0x80;
    ShaAdd(s, &pad, 1);
    unsigned char zero = 0;
    while (s.Used != 56) ShaAdd(s, &zero, 1);
    unsigned char length[8];
    for (int i = 0; i < 8; ++i) length[i] = (unsigned char)(bits >> (56 - 8 * i));
    ShaAdd(s, length, 8);
    for (int i = 0; i < 8; ++i)
    {
      out[i * 4] = (unsigned char)(s.H[i] >> 24); out[i * 4 + 1] = (unsigned char)(s.H[i] >> 16);
      out[i * 4 + 2] = (unsigned char)(s.H[i] >> 8); out[i * 4 + 3] = (unsigned char)s.H[i];
    }
  }
  // The DLL's build id: its file's SHA-256, the first 12 hex digits (lowercase, as the notes name builds)
  void ReadBuild()
  {
    if (g_Build[0]) return;
    HANDLE h = CreateFileW(g_DllPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) { CopyZ(g_Build, sizeof(g_Build), "unreadable", 10); return; }
    Sha256 s;
    ShaInit(s);
    DWORD got = 0;
    unsigned __int64 total = 0;
    while (ReadFile(h, g_Big->Chunk, sizeof(g_Big->Chunk), &got, nullptr) && got)
    {
      ShaAdd(s, g_Big->Chunk, got);
      total += got;
    }
    CloseHandle(h);
    unsigned char digest[32];
    ShaEnd(s, digest);
    const char lower[] = "0123456789abcdef";
    for (int i = 0; i < 6; ++i) { g_Build[i * 2] = lower[digest[i] >> 4]; g_Build[i * 2 + 1] = lower[digest[i] & 15]; }
    g_Build[12] = 0;
    g_DllBytes = total;
  }

  // ---------------------------------------------------------------------------------------------------------------
  // The exe's PE header and version (read under __try; the headers, not the code)
  // ---------------------------------------------------------------------------------------------------------------
  struct ExeInfo { DWORD TimeStamp; DWORD SizeOfImage; DWORD VersionMs, VersionLs; bool Read, HasVersion; };
  void ReadExeInfo(ExeInfo* out)
  {
    out->Read = false;
    out->HasVersion = false;
    if (!g_ExeBase) return;
    __try
    {
      const BYTE* base = (const BYTE*)g_ExeBase;
      const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
      if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
      const IMAGE_NT_HEADERS64* nt = (const IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
      if (nt->Signature != IMAGE_NT_SIGNATURE) return;
      out->TimeStamp = nt->FileHeader.TimeDateStamp;
      out->SizeOfImage = nt->OptionalHeader.SizeOfImage;
      out->Read = true;
      // The version resource, walked by hand (FindResource can load .mui files)
      const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_RESOURCE];
      if (!dir.VirtualAddress || nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_RESOURCE) return;
      const BYTE* root = base + dir.VirtualAddress;
      const IMAGE_RESOURCE_DIRECTORY* types = (const IMAGE_RESOURCE_DIRECTORY*)root;
      const IMAGE_RESOURCE_DIRECTORY_ENTRY* e = (const IMAGE_RESOURCE_DIRECTORY_ENTRY*)(types + 1);
      int count = types->NumberOfNamedEntries + types->NumberOfIdEntries;
      for (int i = 0; i < count && i < 64; ++i)
      {
        if (e[i].NameIsString || e[i].Id != 16 || !e[i].DataIsDirectory) continue;
        const IMAGE_RESOURCE_DIRECTORY* names = (const IMAGE_RESOURCE_DIRECTORY*)(root + e[i].OffsetToDirectory);
        const IMAGE_RESOURCE_DIRECTORY_ENTRY* n = (const IMAGE_RESOURCE_DIRECTORY_ENTRY*)(names + 1);
        if (!(names->NumberOfNamedEntries + names->NumberOfIdEntries) || !n->DataIsDirectory) return;
        const IMAGE_RESOURCE_DIRECTORY* langs = (const IMAGE_RESOURCE_DIRECTORY*)(root + n->OffsetToDirectory);
        const IMAGE_RESOURCE_DIRECTORY_ENTRY* l = (const IMAGE_RESOURCE_DIRECTORY_ENTRY*)(langs + 1);
        if (!(langs->NumberOfNamedEntries + langs->NumberOfIdEntries) || l->DataIsDirectory) return;
        const IMAGE_RESOURCE_DATA_ENTRY* data = (const IMAGE_RESOURCE_DATA_ENTRY*)(root + l->OffsetToData);
        const BYTE* p = base + data->OffsetToData;
        DWORD size = data->Size;
        for (DWORD at = 0; at + 16 <= size && at < 4096; at += 4)
          if (*(const DWORD*)(p + at) == 0xFEEF04BD)
          {
            out->VersionMs = *(const DWORD*)(p + at + 8);
            out->VersionLs = *(const DWORD*)(p + at + 12);
            out->HasVersion = true;
            return;
          }
        return;
      }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
  }

  // ---------------------------------------------------------------------------------------------------------------
  // Faith's place, the frame, the threads' roles
  // ---------------------------------------------------------------------------------------------------------------
  bool ReadPlace(float* out)
  {
    for (int tries = 0; tries < 2; ++tries)
    {
      unsigned s1 = g_PlaceSeq.load(std::memory_order_acquire);
      if (s1 & 1) continue;
      int has = g_PlaceHas.load(std::memory_order_relaxed);
      unsigned x = g_PlaceBits[0].load(std::memory_order_relaxed);
      unsigned y = g_PlaceBits[1].load(std::memory_order_relaxed);
      unsigned z = g_PlaceBits[2].load(std::memory_order_relaxed);
      std::atomic_thread_fence(std::memory_order_acquire);
      if (g_PlaceSeq.load(std::memory_order_relaxed) != s1) continue;
      if (!has) return false;
      out[0] = BitsFloat(x); out[1] = BitsFloat(y); out[2] = BitsFloat(z);
      return true;
    }
    return false;
  }
  void PublishPlace(const float* place)
  {
    if (g_PlaceBusy.exchange(1, std::memory_order_acquire))
      return;   // another thread publishes right now: this frame's place is skipped
    unsigned s = g_PlaceSeq.load(std::memory_order_relaxed);
    g_PlaceSeq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    g_PlaceHas.store(place ? 1 : 0, std::memory_order_relaxed);
    if (place)
    {
      g_PlaceBits[0].store(FloatBits(place[0]), std::memory_order_relaxed);
      g_PlaceBits[1].store(FloatBits(place[1]), std::memory_order_relaxed);
      g_PlaceBits[2].store(FloatBits(place[2]), std::memory_order_relaxed);
    }
    g_PlaceSeq.store(s + 2, std::memory_order_release);
    g_PlaceBusy.store(0, std::memory_order_release);
  }
  thread_local unsigned t_Roles = 0;
  void AddRole(unsigned role)
  {
    if ((t_Roles & role) == role)
      return;
    t_Roles |= role;
    DWORD tid = GetCurrentThreadId();
    for (int i = 0; i < ThreadsMost; ++i)
    {
      DWORD cur = g_ThreadTid[i].load(std::memory_order_acquire);
      if (cur == 0)
      {
        DWORD expected = 0;
        if (g_ThreadTid[i].compare_exchange_strong(expected, tid))
          cur = tid;
        else
          cur = expected;
      }
      if (cur == tid)
      {
        g_ThreadRoles[i].fetch_or(role, std::memory_order_relaxed);
        return;
      }
    }
  }
  unsigned RolesOf(DWORD tid)
  {
    for (int i = 0; i < ThreadsMost; ++i)
    {
      DWORD cur = g_ThreadTid[i].load(std::memory_order_acquire);
      if (!cur) return 0;
      if (cur == tid) return g_ThreadRoles[i].load(std::memory_order_relaxed);
    }
    return 0;
  }
  void PRoles(Out& o, unsigned roles)
  {
    static const char* const Names[5] = { "game", "server", "render", "writer", "tools" };
    bool first = true;
    for (int i = 0; i < 5; ++i)
      if (roles & (1u << i))
      {
        if (!first) PC(o, '+');
        PS(o, Names[i]);
        first = false;
      }
  }

  // ---------------------------------------------------------------------------------------------------------------
  // The rings
  // ---------------------------------------------------------------------------------------------------------------
  Ring& RingOf(int kind) { return g_Kinds[kind].Prio ? g_Prio : g_Main; }
  Slot* Claim(Ring& r, unsigned __int64& pos)
  {
    pos = r.Head.load(std::memory_order_relaxed);
    for (int tries = 0; tries < 64; ++tries)
    {
      Slot* s = &r.Slots[pos & r.Mask];
      unsigned __int64 seq = s->Seq.load(std::memory_order_acquire);
      __int64 dif = (__int64)(seq - pos);
      if (dif == 0)
      {
        if (r.Head.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
          return s;
      }
      else if (dif < 0)
        return nullptr;   // full
      else
        pos = r.Head.load(std::memory_order_relaxed);
    }
    return nullptr;
  }
  // The publish: a compare-exchange, so a slot the writer skipped as stuck isn't published over
  bool Publish(Slot* s, unsigned __int64 pos)
  {
    unsigned __int64 expected = pos;
    return s->Seq.compare_exchange_strong(expected, pos + 1, std::memory_order_release, std::memory_order_relaxed);
  }
  void AfterPush(Ring& r, unsigned __int64 pos)
  {
    unsigned __int64 used = pos + 1 - r.Tail.load(std::memory_order_relaxed);
    if (used > r.Cap) used = r.Cap;   // (the tail moves at a batch's end; its slots are free again before that)
    unsigned u = (unsigned)used;
    unsigned peak = r.Peak.load(std::memory_order_relaxed);
    while (u > peak && !r.Peak.compare_exchange_weak(peak, u, std::memory_order_relaxed)) {}
    // Half full: the writer is raised to normal priority and woken (once until it's calm again)
    if (used > r.Cap / 2 && !g_Boosted.exchange(true, std::memory_order_relaxed))
    {
      SetThreadPriority(g_WriterThread, THREAD_PRIORITY_NORMAL);
      SetEvent(g_Wake);
    }
  }
  void MakeStamp(Stamp& st, int kind, unsigned char variant)
  {
    st.Qpc = Qpc();
    st.Tid = GetCurrentThreadId();
    st.Frame = g_Frame.load(std::memory_order_relaxed);
    st.Kind = (unsigned short)kind;
    st.Variant = variant;
    st.HasPlace = ReadPlace(st.Place) ? 1 : 0;
    if (!st.HasPlace) { st.Place[0] = st.Place[1] = st.Place[2] = 0; }
  }
#ifdef PLAYLOG_HARNESS
  std::atomic<int> g_HarnessStallKind{ 0 };
#endif
  // A record into its ring. The stamp is taken before the claim; nothing between the claim and the publish can fault.
  bool Push(int kind, unsigned char variant, const void* body, int size)
  {
    if (kind <= K_None || kind >= K_Count || !g_Big)
      return false;
    g_Noted[kind].fetch_add(1, std::memory_order_relaxed);
    Stamp st;
    MakeStamp(st, kind, variant);
    Ring& r = RingOf(kind);
    unsigned __int64 pos;
    Slot* s = Claim(r, pos);
    if (!s)
    {
      g_Dropped[kind].fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    s->St = st;
    memcpy(&s->B, body, (size_t)size);
#ifdef PLAYLOG_HARNESS
    int stallKind = kind;
    if (g_HarnessStallKind.load() == kind && g_HarnessStallKind.compare_exchange_strong(stallKind, 0))
      Sleep(1500);   // (the harness: a producer stopped between its claim and its publish)
#endif
    if (!Publish(s, pos))
    {
      // (skipped as stuck by the writer meanwhile: that skip is in g_LostStuck too)
      g_Lost[kind].fetch_add(1, std::memory_order_relaxed);
      g_LateLost.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    AfterPush(r, pos);
    return true;
  }
  // The note cost: 1 in 32 calls timed with the time-stamp counter
  inline bool CostSample(unsigned __int64* at)
  {
    if ((g_PushCalls.fetch_add(1, std::memory_order_relaxed) & 31) != 0) return false;
    *at = __rdtsc();
    return true;
  }
  inline void CostEnd(unsigned __int64 at)
  {
    unsigned __int64 d = __rdtsc() - at;
    g_CostSum.fetch_add(d, std::memory_order_relaxed);
    g_CostCount.fetch_add(1, std::memory_order_relaxed);
    unsigned __int64 m = g_CostMax.load(std::memory_order_relaxed);
    while (d > m && !g_CostMax.compare_exchange_weak(m, d, std::memory_order_relaxed)) {}
  }

  // ---------------------------------------------------------------------------------------------------------------
  // The mailbox (the writer's CT.log lines, printed by StampPresent on the render thread)
  // ---------------------------------------------------------------------------------------------------------------
  void Mail(const char* text)
  {
    int n = Len(text, 255);
    int expected = 0;
    if (g_MailQueued == 0 && g_MailState.compare_exchange_strong(expected, 1))
    {
      CopyZ(g_MailText, sizeof(g_MailText), text, n);
      g_MailState.store(2, std::memory_order_release);
      return;
    }
    if (g_MailQueued < 4)
      CopyZ(g_Big->MailQueue[g_MailQueued++], 256, text, n);
  }
  void MailPending()
  {
    while (g_MailQueued)
    {
      int expected = 0;
      if (!g_MailState.compare_exchange_strong(expected, 1))
        return;
      CopyZ(g_MailText, sizeof(g_MailText), g_Big->MailQueue[0], Len(g_Big->MailQueue[0], 255));
      g_MailState.store(2, std::memory_order_release);
      for (int i = 1; i < g_MailQueued; ++i)
        memcpy(g_Big->MailQueue[i - 1], g_Big->MailQueue[i], 256);
      --g_MailQueued;
    }
  }

  // ---------------------------------------------------------------------------------------------------------------
  // The file
  // ---------------------------------------------------------------------------------------------------------------
  // The buffer to the file (one WriteFile). The part's size before it is kept, so the process end can tell how much
  // of a write in flight landed.
  bool WriteOut()
  {
    HANDLE h = g_File.load(std::memory_order_relaxed);
    LONG from = g_BufWritten, to = g_BufFilled;
    if (!h || to <= from)
    {
      if (to <= from) g_BufWritten = g_BufFilled = 0;
      return true;
    }
    g_SizeBefore = (__int64)g_PartBytes;
    g_InFlightLen = to - from;
    g_InFlight = 1;
    __int64 t0 = Qpc();
    DWORD done = 0;
    BOOL ok = WriteFile(h, g_Big->Buffer + from, (DWORD)(to - from), &done, nullptr);
    __int64 t1 = Qpc();
    g_InFlight = 0;
    if ((unsigned __int64)(t1 - t0) > g_WriteMaxTicks) g_WriteMaxTicks = (unsigned __int64)(t1 - t0);
    if (done > (DWORD)(to - from)) done = (DWORD)(to - from);
    g_BufWritten = from + (LONG)done;
    g_PartBytes += done;
    g_SessionBytes += done;
    if (g_BufWritten >= g_BufFilled)
      g_BufWritten = g_BufFilled = 0;
    if (!ok)
    {
      ++g_WriteErrors;
      g_LastWriteError = GetLastError();
      return false;
    }
    return true;
  }
  bool Room(int bytes)
  {
    if (BufferBytes - g_BufFilled >= bytes) return true;
    WriteOut();
    if (g_BufWritten == 0 && g_BufFilled == 0) return true;
    // Not all of it could be written: what's left is moved to the start
    LONG keep = g_BufFilled - g_BufWritten;
    if (keep > 0 && g_BufWritten > 0)
    {
      memmove(g_Big->Buffer, g_Big->Buffer + g_BufWritten, (size_t)keep);
      g_BufWritten = 0;
      g_BufFilled = keep;
    }
    return BufferBytes - g_BufFilled >= bytes;
  }

  // One line: its envelope, then its "d" object (Begin), closed by End
  struct LineOut { Out O; D Dd; int Kind; char* Start; bool Ok; };
  void PEnvelope(LineOut& L, int kind, const char* name, __int64 qpc, DWORD tid, unsigned frame, bool hasPlace,
    const float* place, bool writer)
  {
    Out& o = L.O;
    PS(o, "{\"n\":");
    PU(o, g_N);
    __int64 t = qpc;
    bool clamped = false;
    if (t < g_LastQpc) { t = g_LastQpc; clamped = true; }
    else g_LastQpc = t;
    PS(o, ",\"t\":"); PT(o, t);
    if (clamped) { PS(o, ",\"t0\":"); PT(o, qpc); }
    PS(o, ",\"w\":\""); PClock(o, WallOf(qpc)); PC(o, '"');
    PS(o, ",\"k\":\""); PS(o, name); PC(o, '"');
    PS(o, ",\"th\":\"");
    unsigned roles = writer ? (unsigned)R_Writer : RolesOf(tid);
    if (roles) PRoles(o, roles);
    else { PC(o, 't'); PU(o, tid); }
    PS(o, "\",\"fr\":"); PU(o, frame);
    PS(o, ",\"lv\":"); PJ(o, g_Level, g_LevelLen);
    PS(o, ",\"ms\":"); PJ(o, g_Running, g_RunningLen);
    PS(o, ",\"p\":");
    if (hasPlace)
    {
      PC(o, '['); PF(o, place[0], 2); PC(o, ','); PF(o, place[1], 2); PC(o, ','); PF(o, place[2], 2); PC(o, ']');
    }
    else PS(o, "null");
    PS(o, ",\"st\":\"");
    if (g_StL) PC(o, 'L');
    if (g_StP) PC(o, 'P');
    if (g_StD) PC(o, 'D');
    if (g_StR) PC(o, 'R');
    if (g_StC) PC(o, 'C');
    PS(o, "\",\"d\":{");
    (void)kind;
  }
  bool Begin(LineOut& L, int kind, const char* name, __int64 qpc, DWORD tid, unsigned frame, bool hasPlace,
    const float* place, bool writer, int room = LineRoom)
  {
    L.Ok = false;
    L.Kind = kind;
    if (!Room(room))
    {
      g_Lost[kind].fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    L.Start = g_Big->Buffer + g_BufFilled;
    L.O.P = L.Start;
    L.O.E = L.Start + room - 8;    // (8 bytes kept back: End gives them back for the "}}\n", so it always fits)
    L.Dd.O = &L.O;
    L.Dd.First = true;
    ++g_N;
    PEnvelope(L, kind, name, qpc, tid, frame, hasPlace, place, writer);
    L.Ok = true;
    return true;
  }
  bool BeginWriter(LineOut& L, int kind, int room = LineRoom)
  {
    L.Ok = false;
    if (g_Lifeline && !g_Kinds[kind].Prio)
    {
      g_Skipped[kind].fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    float place[3];
    bool has = ReadPlace(place);
    // (in a batch: its time, so the batch's later lines aren't clamped behind a line stamped now)
    __int64 qpc = g_InBatch && g_LastQpc ? g_LastQpc : Qpc();
    return Begin(L, kind, g_Kinds[kind].Name, qpc, g_WriterTid, g_Frame.load(std::memory_order_relaxed), has, place, true,
      room);
  }
  void End(LineOut& L)
  {
    if (!L.Ok) return;
    if (L.O.P >= L.O.E)
    {
      // Too long (it can't be, by the rooms): the line is written again with no data
      L.O.P = L.Start;
      L.O.E = L.Start + 4096;
      PEnvelope(L, L.Kind, g_Kinds[L.Kind].Name, g_LastQpc, g_WriterTid, 0, false, nullptr, true);
      PS(L.O, "\"cut\":\"the line was too long\"");
    }
    L.O.E += 8;   // (the bytes Begin kept back, inside what Room reserved: a body that ran to its end keeps its "}}\n")
    PS(L.O, "}}\n");
    g_BufFilled = (LONG)(L.O.P - g_Big->Buffer);
    g_NCommitted = g_N;
    g_Lines.fetch_add(1, std::memory_order_relaxed);
    g_Written[L.Kind].fetch_add(1, std::memory_order_relaxed);
  }
  void LogLine(const char* text)
  {
    LineOut L;
    if (!BeginWriter(L, K_LogNote)) return;
    KZ(L.Dd, "text", text);
    End(L);
  }

  void PathOf(wchar_t* out, int cap, const wchar_t* suffix)
  {
    out[0] = 0;
    WCat(out, cap, g_Folder);
    WCat(out, cap, L"\\");
    WCat(out, cap, g_Stem);
    WCat(out, cap, suffix);
  }
  // index.jsonl: opened, one line appended, closed (both processes of a double start may write it)
  void IndexLine(const char* line, int len)
  {
    wchar_t path[MAX_PATH];
    path[0] = 0;
    WCat(path, MAX_PATH, g_Folder);
    WCat(path, MAX_PATH, L"\\index.jsonl");
    for (int tries = 0; tries < 5; ++tries)
    {
      HANDLE h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (h != INVALID_HANDLE_VALUE)
      {
        DWORD done = 0;
        WriteFile(h, line, (DWORD)len, &done, nullptr);
        CloseHandle(h);
        return;
      }
      if (GetLastError() != ERROR_SHARING_VIOLATION)
        return;
      Sleep(20);
    }
  }
  void IndexEvent(const char* ev)
  {
    char line[1024];
    Out o{ line, line + sizeof(line) - 2 };
    D d{ &o, true };
    PC(o, '{');
    KZ(d, "k", ev);
    KZ(d, "session", g_Session);
    KZ(d, "file", g_FileNameUtf8);
    KU(d, "pid", g_Pid);
    K(d, "wall"); PC(o, '"'); PDate(o, LocalNow100()); PC(o, '"');
    KT(d, "t", Qpc());
    KZ(d, "build", g_Build);
    if (ev[8] == 'e')   // "session.end"
    {
      KU(d, "lines", g_Lines.load());
      unsigned __int64 dropped = 0;
      for (int k = 0; k < K_Count; ++k) dropped += g_Dropped[k].load() + g_Lost[k].load();
      KU(d, "dropped", dropped + StuckNotCounted());
      KZ(d, "how", g_EndHow ? g_EndHow : "?");
    }
    PS(o, "}\n");
    IndexLine(line, (int)(o.P - line));
  }

  void CheckDisk(bool atOpen)
  {
    ULARGE_INTEGER freeToUs{}, total{}, freeAll{};
    if (!GetDiskFreeSpaceExW(g_Folder, &freeToUs, &total, &freeAll))
      return;
    g_DiskFree = freeToUs.QuadPart;
    if (g_DiskFree < g_StopFree && !g_DiskStopped)
    {
      if (!atOpen)
      {
        LineOut L;
        if (BeginWriter(L, K_LogNote))
        {
          KZ(L.Dd, "text", "stopped: the disk is nearly full");
          KU(L.Dd, "free_mb", g_DiskFree >> 20);
          End(L);
        }
        WriteOut();
      }
      g_DiskStopped = true;
      Mail("Playthrough log: stopped writing, the disk has less than 512 MB free");
    }
    else if (g_DiskFree < g_LifelineFree && !g_Lifeline)
    {
      g_Lifeline = true;
      LineOut L;
      if (!atOpen && BeginWriter(L, K_LogNote))
      {
        KZ(L.Dd, "text", "lifeline: only the priority lines are written from here (the disk has under 2 GB free)");
        KU(L.Dd, "free_mb", g_DiskFree >> 20);
        End(L);
      }
      Mail("Playthrough log: the disk has under 2 GB free, only the main events are written from here");
    }
  }

  void HeaderLine();
  void ThreadLine(DWORD tid, __int64 qpc);
  bool OpenPart(int part)
  {
    wchar_t path[MAX_PATH];
    wchar_t base[96];
    base[0] = 0;
    WCat(base, 96, g_Stem);
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 10; ++attempt)
    {
      if (part == 1 && attempt > 0)
      {
        // The name is taken: a suffix (_2, _3, ...)
        g_Stem[0] = 0;
        WCat(g_Stem, 96, base);
        WCat(g_Stem, 96, L"_");
        WCatU(g_Stem, 96, (unsigned)attempt + 1, 0);
      }
      wchar_t suffix[32];
      suffix[0] = 0;
      if (part > 1) { WCat(suffix, 32, L".part"); WCatU(suffix, 32, (unsigned)part, 0); }
      WCat(suffix, 32, L".jsonl");
      PathOf(path, MAX_PATH, suffix);
      h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL,
        nullptr);
      if (h != INVALID_HANDLE_VALUE || GetLastError() != ERROR_FILE_EXISTS || part > 1)
        break;
    }
    if (h == INVALID_HANDLE_VALUE)
    {
      if (part == 1)
      {
        g_FileFailed = true;
        char text[200];
        Out o{ text, text + sizeof(text) - 1 };
        PS(o, "Playthrough log: the file couldn't be made (error ");
        PU(o, GetLastError());
        PS(o, "), nothing is written");
        *o.P = 0;
        Mail(text);
      }
      return false;
    }
    if (g_PartCount < PartsMost)
      g_Parts[g_PartCount++] = h;
    g_File.store(h, std::memory_order_release);
    g_Part = part;
    g_PartNow.store(part, std::memory_order_relaxed);
    g_PartBytes = 0;
    if (part == 1)
    {
      ToUtf8(g_StemUtf8, sizeof(g_StemUtf8), g_Stem);
      Out o{ g_FileNameUtf8, g_FileNameUtf8 + sizeof(g_FileNameUtf8) - 1 };
      PS(o, g_StemUtf8);
      PS(o, ".jsonl");
      *o.P = 0;
      g_Opened.store(true, std::memory_order_release);
    }
    HeaderLine();
    ThreadLine(g_WriterTid, g_Part == 1 ? g_Qpc0 : Qpc());   // the writer's own thread line
    return true;
  }
  void OpenFirst()
  {
    CreateDirectoryW(g_Parent, nullptr);
    CreateDirectoryW(g_Folder, nullptr);
    CheckDisk(true);
    if (g_DiskStopped)
      return;
    ReadBuild();
    if (!OpenPart(1))
      return;
    g_OpenedQpc = Qpc();
    g_LastStats = g_LastClock = g_LastFrameStats = g_OpenedQpc;
    IndexEvent("session.start");
    char text[400];
    Out o{ text, text + sizeof(text) - 1 };
    PS(o, "Playthrough log: file Cinematic Tools\\Playthrough\\");
    PS(o, g_FileNameUtf8);
    if (g_Lifeline) PS(o, " (lifeline: under 2 GB free on the disk)");
    *o.P = 0;
    Mail(text);
    if (g_Lifeline)
      LogLine("lifeline: only the priority lines are written (the disk has under 2 GB free)");
  }
  // A new part at the cap (the old one stays open until the process ends: a crash-path write on a closed handle's
  // value given to another file would write into that file)
  void MaybeRotate()
  {
    if (g_Exiting || g_NoRotate || g_PartBytes + (unsigned __int64)(g_BufFilled - g_BufWritten) < g_PartCap)
      return;
    if (g_PartCount >= PartsMost)
    {
      if (!g_Lifeline) { g_Lifeline = true; LogLine("lifeline: no more parts can be made"); }
      return;
    }
    LineOut L;
    if (BeginWriter(L, K_LogNote))
    {
      KZ(L.Dd, "text", "this part is full; the log goes on in the next part");
      KU(L.Dd, "next_part", (unsigned __int64)g_Part + 1);
      End(L);
    }
    WriteOut();
    if (OpenPart(g_Part + 1))
      CheckDisk(false);
  }
  void CheckSessionCap()
  {
    if (!g_Lifeline && g_SessionBytes >= g_SessionCap)
    {
      g_Lifeline = true;
      LineOut L;
      if (BeginWriter(L, K_LogNote))
      {
        KZ(L.Dd, "text", "lifeline: the session's cap is reached, only the priority lines are written from here");
        KU(L.Dd, "session_bytes", g_SessionBytes);
        End(L);
      }
      Mail("Playthrough log: the session's 2 GB cap is reached, only the main events are written from here");
    }
  }

  // ---------------------------------------------------------------------------------------------------------------
  // The writer's state machine and caches
  // ---------------------------------------------------------------------------------------------------------------
  bool RecInt(const Slot& s, const char* key, __int64* v)
  {
    int kind = s.St.Kind;
    if (s.St.Variant == V_Generic || s.St.Variant == V_Raw)
    {
      for (int i = 0; i < 4; ++i)
        if (g_Kinds[kind].Key[i] && StrEq(g_Kinds[kind].Key[i], key))
        {
          if (s.St.Variant == V_Generic) { *v = s.B.G.V[i]; return true; }
          if (i < 2) { *v = i == 0 ? s.B.R.A : s.B.R.B; return true; }
        }
      return false;
    }
    if (s.St.Variant == V_Fields)
    {
      int count = s.B.F.Count;
      if (count > FieldArea / FieldBytes) count = FieldArea / FieldBytes;
      for (int i = 0; i < count; ++i)
      {
        FieldEntry e;
        memcpy(&e, s.B.F.Area + i * FieldBytes, sizeof(e));
        if (e.Key && KeyOk(e.Key) && StrEq(e.Key, key) &&
            (e.Type == FT_Int || e.Type == FT_Uint || e.Type == FT_Hex || e.Type == FT_Bool))
        {
          *v = e.V;
          return true;
        }
      }
    }
    return false;
  }
  // A record's string by its key: *p, *len, and *cut (when given) whether its producer cut it (longer, a fault)
  bool RecStr(const Slot& s, const char* key, const char** p, int* len, bool* cut = nullptr)
  {
    int kind = s.St.Kind;
    if (s.St.Variant == V_Generic)
    {
      for (int i = 0; i < 2; ++i)
        if (g_Kinds[kind].SKey[i] && StrEq(g_Kinds[kind].SKey[i], key) && (s.B.G.Trunc[i] & Given))
        {
          *p = s.B.G.S[i];
          *len = s.B.G.Len[i] > TextMost ? TextMost : s.B.G.Len[i];
          if (cut) *cut = (s.B.G.Trunc[i] & 3) != 0;
          return true;
        }
      return false;
    }
    if (s.St.Variant == V_Fields)
    {
      int count = s.B.F.Count;
      if (count > FieldArea / FieldBytes) count = FieldArea / FieldBytes;
      for (int i = 0; i < count; ++i)
      {
        FieldEntry e;
        memcpy(&e, s.B.F.Area + i * FieldBytes, sizeof(e));
        if (e.Key && KeyOk(e.Key) && StrEq(e.Key, key) && e.Type == FT_Str && e.Aux + e.Len <= (unsigned)FieldArea)
        {
          *p = (const char*)s.B.F.Area + e.Aux;
          *len = e.Len;
          if (cut) *cut = e.Trunc != 0;
          return true;
        }
      }
    }
    return false;
  }

  MissionEntry* MissionOf(__int64 entity, bool add)
  {
    MissionEntry* free = nullptr;
    MissionEntry* oldest = nullptr;
    for (int i = 0; i < MissionsMost; ++i)
    {
      MissionEntry& m = g_Big->Missions[i];
      if (m.Used && m.Entity == entity) return &m;
      if (!m.Used && !free) free = &m;
      if (m.Used && m.Gone && (!oldest || m.SeenQpc < oldest->SeenQpc)) oldest = &m;
    }
    if (!add) return nullptr;
    MissionEntry* m = free ? free : oldest;
    if (!m) return nullptr;
    memset(m, 0, sizeof(*m));
    m->Used = true;
    m->Entity = entity;
    return m;
  }
  void SetRunning(const char* name, int len)
  {
    CopyZ(g_Running, sizeof(g_Running), name, len);
    g_RunningLen = Len(g_Running, sizeof(g_Running));
  }
  void RunningFromCache()
  {
    MissionEntry* best = nullptr;
    for (int i = 0; i < MissionsMost; ++i)
    {
      MissionEntry& m = g_Big->Missions[i];
      if (m.Used && !m.Gone && m.Running && (!best || m.StartQpc > best->StartQpc)) best = &m;
    }
    if (best) SetRunning(best->Name, best->NameLen);
    else SetRunning("", 0);
  }
  void NoteMissionEvent(int what, const MissionEntry* m, __int64 qpc)
  {
    MissionEvent& e = g_Big->MissionEvents[g_MissionEventAt];
    e.Qpc = qpc;
    e.What = what;
    e.NameLen = 0;
    e.Name[0] = 0;
    if (m) { CopyZ(e.Name, sizeof(e.Name), m->Name, m->NameLen); e.NameLen = Len(e.Name, sizeof(e.Name)); }
    g_MissionEventAt = (g_MissionEventAt + 1) % MissionEventsMost;
    if (g_MissionEventCount < MissionEventsMost) ++g_MissionEventCount;
  }
  void MissionLine(int kind, MissionEntry* m, __int64 qpc, const char* why)
  {
    LineOut L;
    float place[3];
    bool has = ReadPlace(place);
    if (!Begin(L, kind, g_Kinds[kind].Name, qpc, g_WriterTid, g_Frame.load(), has, place, true)) return;
    KX(L.Dd, "entity", (unsigned __int64)m->Entity);
    KS(L.Dd, "name", m->Name, m->NameLen);
    KI_(L.Dd, "index", m->Index);
    if (kind == K_MissionStop)
    {
      if (m->StartQpc) KF(L.Dd, "duration", (double)MsOf(qpc - m->StartQpc) / 1000.0, 1);
      if (why) KZ(L.Dd, "why", why);
    }
    End(L);
    g_FlushPending = true;
  }

  EntityEntry* EntityOf(__int64 entity, int kind, bool add)
  {
    unsigned h = (unsigned)((unsigned __int64)entity * 0x9E3779B97F4A7C15ull >> 52) & (EntitiesMost - 1);
    EntityEntry* oldest = nullptr;
    for (int i = 0; i < 16; ++i)
    {
      EntityEntry& e = g_Big->Entities[(h + i) & (EntitiesMost - 1)];
      if (e.Used && e.Entity == entity && e.Kind == kind) return &e;
      if (!e.Used)
      {
        if (!add) return nullptr;
        e.Used = 1; e.Entity = entity; e.Kind = kind; e.MadeQpc = 0;
        return &e;
      }
      if (!oldest || e.MadeQpc < oldest->MadeQpc) oldest = &e;
    }
    if (!add || !oldest) return nullptr;
    oldest->Used = 1; oldest->Entity = entity; oldest->Kind = kind; oldest->MadeQpc = 0;
    return oldest;
  }
  VoiceEntry* VoiceOf(__int64 node, __int64 slot, bool add)
  {
    VoiceEntry* oldest = nullptr;
    for (int i = 0; i < VoicesMost; ++i)
    {
      VoiceEntry& v = g_Big->Voices[i];
      if (v.Used && v.Node == node && v.SlotNo == slot) return &v;
      if (!oldest || !v.Used || (oldest->Used && v.StartQpc < oldest->StartQpc)) oldest = &v;
    }
    if (!add || !oldest) return nullptr;
    oldest->Used = 1; oldest->Node = node; oldest->SlotNo = slot; oldest->StartQpc = 0;
    return oldest;
  }

  // Repeats: the same line (kind and content) again within RepeatWindowMs of its last is left out and counted;
  // "repeat" lines say how many at the flush points and every minute
  bool IsRepeat(int kind, unsigned __int64 hash, const char* key, int keyLen, __int64 qpc)
  {
    if (!hash) hash = 1;
    unsigned at = (unsigned)(hash & (RepeatsMost - 1));
    RepeatEntry* free = nullptr;
    RepeatEntry* oldest = nullptr;
    __int64 window = TicksOfMs(RepeatWindowMs);
    for (int i = 0; i < 8; ++i)
    {
      RepeatEntry& e = g_Big->Repeats[(at + i) & (RepeatsMost - 1)];
      if (e.Hash == hash && e.Kind == kind)
      {
        if (qpc - e.LastQpc <= window && qpc >= e.LastQpc - window)
        {
          if (!e.N) e.FirstSupQpc = qpc;
          ++e.N;
          e.LastSupQpc = qpc;
          if (qpc > e.LastQpc) e.LastQpc = qpc;
          return true;
        }
        if (qpc > e.LastQpc) e.LastQpc = qpc;
        return false;
      }
      if (!e.Hash && !free) free = &e;
      if (e.Hash && !e.N && (!oldest || e.LastQpc < oldest->LastQpc)) oldest = &e;
    }
    RepeatEntry* e = free ? free : oldest;
    if (!e) return false;
    e->Hash = hash;
    e->Kind = (unsigned short)kind;
    e->LastQpc = qpc;
    e->N = 0;
    if (keyLen > (int)sizeof(e->Key)) keyLen = (int)sizeof(e->Key);
    if (keyLen < 0) keyLen = 0;
    memcpy(e->Key, key, (size_t)keyLen);
    e->KeyLen = (unsigned char)keyLen;
    return false;
  }
  void RepeatLines()
  {
    for (int i = 0; i < RepeatsMost; ++i)
    {
      RepeatEntry& e = g_Big->Repeats[i];
      if (!e.Hash || !e.N) continue;
      LineOut L;
      if (!BeginWriter(L, K_Repeat)) return;
      KZ(L.Dd, "of", g_Kinds[e.Kind < K_Count ? e.Kind : 0].Name);
      KS(L.Dd, "key", e.Key, e.KeyLen);
      KU(L.Dd, "n", e.N);
      KT(L.Dd, "first", e.FirstSupQpc);
      KT(L.Dd, "last", e.LastSupQpc);
      End(L);
      e.N = 0;
    }
  }

  void ThreadLine(DWORD tid, __int64 qpc)
  {
    unsigned roles = RolesOf(tid);
    ThreadSeen* free = nullptr;
    for (int i = 0; i < WriterThreadsMost; ++i)
    {
      ThreadSeen& t = g_Big->Threads[i];
      if (t.Tid == tid)
      {
        if (t.Roles == roles) return;
        t.Roles = roles;
        free = &t;
        break;
      }
      if (!t.Tid) { t.Tid = tid; t.Roles = roles; free = &t; break; }
    }
    if (!free) return;   // the table is full: no more thread lines
    LineOut L;
    if (!Begin(L, K_Thread, g_Kinds[K_Thread].Name, qpc, g_WriterTid, g_Frame.load(std::memory_order_relaxed), false, nullptr,
      true))
      return;
    KU(L.Dd, "id", tid);
    K(L.Dd, "roles"); PC(L.O, '"'); PRoles(L.O, roles); PC(L.O, '"');
    End(L);
  }

  // ---------------------------------------------------------------------------------------------------------------
  // Formatting a record's data
  // ---------------------------------------------------------------------------------------------------------------
  void PutGenericValue(D& d, const char* key, char fmt, __int64 v)
  {
    switch (fmt)
    {
    case 'i': KI_(d, key, v); break;
    case 'b': KB(d, key, v != 0); break;
    case 'm': KF(d, key, (double)v / 1000.0, 3); break;
    default: KX(d, key, (unsigned __int64)v); break;
    }
  }
  void BodyGeneric(LineOut& L, const Slot& s)
  {
    const KindInfo& ki = g_Kinds[s.St.Kind];
    const GenericBody& g = s.B.G;
    for (int i = 0; i < 4; ++i)
    {
      const char* key = ki.Key[i];
      char fmt = ki.Fmt[i];
      if (!key) { if (!g.V[i]) continue; key = DefaultKeys[i]; fmt = 'x'; }
      PutGenericValue(L.Dd, key, fmt, g.V[i]);
    }
    for (int i = 0; i < 2; ++i)
    {
      if (!(g.Trunc[i] & Given)) continue;
      const char* key = ki.SKey[i] ? ki.SKey[i] : DefaultSKeys[i];
      int len = g.Len[i] > TextMost ? TextMost : g.Len[i];
      unsigned char t = g.Trunc[i] & 3;
      // (masked here, the fourth privacy round's item 7; a config line's text is config.ini's, masked already)
      if (s.St.Kind == K_Config) KS(L.Dd, key, g.S[i], len);
      else
      {
        int n = 0;
        bool cut = false;
        const char* m = WriterMasked(g.S[i], len, t != 0, &n, &cut);
        KS(L.Dd, key, m, n);
        if (cut && !t) t = 1;
      }
      if (t)
      {
        char cutKey[40];
        Out o{ cutKey, cutKey + sizeof(cutKey) - 1 };
        PS(o, key); PS(o, "_cut");
        *o.P = 0;
        KZ(L.Dd, cutKey, t == 2 ? "fault" : "longer");
      }
    }
  }
  void BodyRaw(LineOut& L, const Slot& s)
  {
    const KindInfo& ki = g_Kinds[s.St.Kind];
    const RawBody& r = s.B.R;
    __int64 v[2] = { r.A, r.B };
    for (int i = 0; i < 2; ++i)
    {
      const char* key = ki.Key[i];
      char fmt = ki.Fmt[i];
      if (!key) { if (!v[i]) continue; key = DefaultKeys[i]; fmt = 'x'; }
      PutGenericValue(L.Dd, key, fmt, v[i]);
    }
    int size = r.Size > RawMost ? RawMost : r.Size;
    KU(L.Dd, "size", (unsigned __int64)size);
    if (r.Trunc) KB(L.Dd, "cut", true);
    K(L.Dd, "raw");
    PBytes(L.O, r.Bytes, size);
  }
  void BodyFields(LineOut& L, const Slot& s)
  {
    const Fields& f = s.B.F;
    int count = f.Count;
    if (count > FieldArea / FieldBytes) count = FieldArea / FieldBytes;
    for (int i = 0; i < count; ++i)
    {
      FieldEntry e;
      memcpy(&e, f.Area + i * FieldBytes, sizeof(e));
      // (a key outside the DLL's image: a torn slot's, never read; counted torn)
      bool keyOk = e.Key && KeyOk(e.Key);
      if (!keyOk) g_Torn.fetch_add(1, std::memory_order_relaxed);
      const char* key = keyOk ? e.Key : "?";
      switch (e.Type)
      {
      case FT_Int: KI_(L.Dd, key, e.V); break;
      case FT_Uint: KU(L.Dd, key, (unsigned __int64)e.V); break;
      case FT_Hex: KX(L.Dd, key, (unsigned __int64)e.V); break;
      case FT_Bool: KB(L.Dd, key, e.V != 0); break;
      case FT_Float: { double v; memcpy(&v, &e.V, 8); KF(L.Dd, key, v, 4); break; }
      case FT_Vec3:
      {
        K(L.Dd, key);
        PC(L.O, '[');
        PF(L.O, BitsFloat((unsigned)e.V), 2); PC(L.O, ',');
        PF(L.O, BitsFloat((unsigned)((unsigned __int64)e.V >> 32)), 2); PC(L.O, ',');
        PF(L.O, BitsFloat(e.Aux), 2);
        PC(L.O, ']');
        break;
      }
      case FT_Str:
      case FT_Bytes:
      {
        if (e.Aux > (unsigned)FieldArea || e.Aux + e.Len > (unsigned)FieldArea) { KZ(L.Dd, key, "?"); break; }
        if (e.Type == FT_Str)
        {
          // (masked here: the fourth privacy round's item 7)
          int n = 0;
          bool cut = false;
          const char* m = WriterMasked((const char*)f.Area + e.Aux, e.Len, e.Trunc != 0, &n, &cut);
          KS(L.Dd, key, m, n);
          if (cut && !e.Trunc) e.Trunc = 1;
        }
        else { K(L.Dd, key); PBytes(L.O, f.Area + e.Aux, e.Len); }
        if (e.Trunc)
        {
          char cutKey[48];
          Out o{ cutKey, cutKey + sizeof(cutKey) - 1 };
          PS(o, key); PS(o, "_cut");
          *o.P = 0;
          KZ(L.Dd, cutKey, e.Trunc == 2 ? "fault" : "longer");
        }
        break;
      }
      case FT_Null: K(L.Dd, key); PS(L.O, "null"); break;
      default: break;
      }
    }
    if (f.Cut) KB(L.Dd, "fields_cut", true);
  }
  const char* ManagerName(int m) { return m == M_Client ? "client" : m == M_Server ? "server" : m == M_Core ? "core" : "?"; }
  const MsgText* TextAt(const MsgRecord& m, int offset)
  {
    int count = m.TextCount > MsgTexts ? MsgTexts : m.TextCount;
    for (int i = 0; i < count; ++i)
      if (m.Texts[i].Offset == offset) return &m.Texts[i];
    return nullptr;
  }
  const MsgObj* ObjAt(const MsgRecord& m, int offset)
  {
    int count = m.ObjCount > MsgObjs ? MsgObjs : m.ObjCount;
    for (int i = 0; i < count; ++i)
      if (m.Objs[i].Offset == offset) return &m.Objs[i];
    return nullptr;
  }
  bool PayloadHas(const MsgRecord& m, int offset, int size)
  {
    int at = offset - PTM_PAYLOAD_FROM;
    int len = m.PayloadLen > MsgPayloadMost ? MsgPayloadMost : m.PayloadLen;
    return at >= 0 && at + size <= len;
  }
  unsigned U32At(const MsgRecord& m, int offset) { unsigned v; memcpy(&v, m.Payload + offset - PTM_PAYLOAD_FROM, 4); return v; }
  __int64 I64At(const MsgRecord& m, int offset) { __int64 v; memcpy(&v, m.Payload + offset - PTM_PAYLOAD_FROM, 8); return v; }
  float F32At(const MsgRecord& m, int offset) { float v; memcpy(&v, m.Payload + offset - PTM_PAYLOAD_FROM, 4); return v; }
  // A message's decoded fields. A private one's (privateType): only numbers and class names, never a String or raw
  // bytes (its record holds only its PTM_KEEP bytes; the table's private decoders have no such field either)
  void Decode(D& d, const MsgRecord& m, int decoder, bool privateType)
  {
    const DecRow* dec = DecoderOf(decoder);
    if (!dec) return;
    Open(d, "dec", '{');
    KZ(d, "as", dec->Name);
    for (int i = 0; i < FieldRowCount; ++i)
    {
      const FieldRow& f = g_FieldRows[i];
      if (f.Decoder != decoder) continue;
      if (privateType && (f.Kind == PTM_K_STR || f.Kind == PTM_K_HEX24)) continue;
      const char* name = f.Name;
      switch (f.Kind)
      {
      case PTM_K_U8: if (PayloadHas(m, f.Offset, 1)) KU(d, name, m.Payload[f.Offset - PTM_PAYLOAD_FROM]); break;
      case PTM_K_U32: if (PayloadHas(m, f.Offset, 4)) KU(d, name, U32At(m, f.Offset)); break;
      case PTM_K_I32: if (PayloadHas(m, f.Offset, 4)) KI_(d, name, (int)U32At(m, f.Offset)); break;
      case PTM_K_F32: if (PayloadHas(m, f.Offset, 4)) KF(d, name, F32At(m, f.Offset), 4); break;
      case PTM_K_I64: if (PayloadHas(m, f.Offset, 8)) KI_(d, name, I64At(m, f.Offset)); break;
      case PTM_K_HEX32: if (PayloadHas(m, f.Offset, 4)) KX(d, name, U32At(m, f.Offset), 8); break;
      case PTM_K_HEX64: if (PayloadHas(m, f.Offset, 8)) KX(d, name, (unsigned __int64)I64At(m, f.Offset), 16); break;
      case PTM_K_VEC3:
        if (PayloadHas(m, f.Offset, 12))
        {
          K(d, name);
          PC(*d.O, '['); PF(*d.O, F32At(m, f.Offset), 3); PC(*d.O, ','); PF(*d.O, F32At(m, f.Offset + 4), 3); PC(*d.O, ',');
          PF(*d.O, F32At(m, f.Offset + 8), 3); PC(*d.O, ']');
        }
        break;
      case PTM_K_CS32: if (PayloadHas(m, f.Offset, 4)) KF(d, name, (double)(int)U32At(m, f.Offset) / 100.0, 2); break;
      case PTM_K_CS64: if (PayloadHas(m, f.Offset, 8)) KF(d, name, (double)I64At(m, f.Offset) / 100.0, 2); break;
      case PTM_K_CS_RUN:
      {
        // the value on a new record, else the value + the delta (arg: the delta's offset | the flag's offset << 8)
        int deltaAt = f.Arg & 0xFF, flagAt = (f.Arg >> 8) & 0xFF;
        if (PayloadHas(m, f.Offset, 8) && PayloadHas(m, deltaAt, 4) && PayloadHas(m, flagAt, 1))
        {
          __int64 v = I64At(m, f.Offset);
          if (!m.Payload[flagAt - PTM_PAYLOAD_FROM]) v += (int)U32At(m, deltaAt);
          KF(d, name, (double)v / 100.0, 2);
        }
        break;
      }
      case PTM_K_PRESENT:
        if (PayloadHas(m, f.Offset, 8))
        {
          unsigned __int64 p = (unsigned __int64)I64At(m, f.Offset);
          KB(d, name, p >= 0x10000 && p <= 0x7FFFFFFFFFFFull);
        }
        break;
      case PTM_K_FLAGHASH:
        if (PayloadHas(m, f.Offset, 4))
        {
          unsigned hash = U32At(m, f.Offset);
          KX(d, name, hash, 8);
          const char* flag = FlagNameOf(hash);
          if (flag)
          {
            char key[48];
            Out o{ key, key + sizeof(key) - 1 };
            PS(o, name); PS(o, "_name");
            *o.P = 0;
            KZ(d, key, flag);
          }
        }
        break;
      case PTM_K_ENUM32:
        if (PayloadHas(m, f.Offset, 4))
        {
          unsigned v = U32At(m, f.Offset);
          KU(d, name, v);
          const char* text = EnumName(decoder, f.Offset, v);
          if (text)
          {
            char key[48];
            Out o{ key, key + sizeof(key) - 1 };
            PS(o, name); PS(o, "_name");
            *o.P = 0;
            KZ(d, key, text);
          }
        }
        break;
      case PTM_K_STR:
      {
        const MsgText* t = TextAt(m, f.Offset);
        if (t) KS(d, name, t->Text, t->Len > MsgTextMost ? MsgTextMost : t->Len);
        else { K(d, name); PS(*d.O, "null"); }
        break;
      }
      case PTM_K_OBJ:
      {
        const MsgObj* ob = ObjAt(m, f.Offset);
        if (ob) KS(d, name, ob->Name, ob->Len > MsgObjMost ? MsgObjMost : ob->Len);
        else { K(d, name); PS(*d.O, "null"); }
        break;
      }
      case PTM_K_HEX24:
        if (PayloadHas(m, f.Offset, 24)) { K(d, name); PBytes(*d.O, m.Payload + f.Offset - PTM_PAYLOAD_FROM, 24); }
        break;
      default:
        break;
      }
    }
    KZ(d, "src", dec->Source);
    Close(d, '}');
  }
  void NoteUnknownType(const MsgRecord& m)
  {
    for (int i = 0; i < UnknownTypesMost; ++i)
    {
      UnknownType& u = g_Big->Unknown[i];
      if (u.Count && u.Id == m.TypeId) { ++u.Count; u.Managers |= 1u << (m.Manager & 3); return; }
      if (!u.Count) { u.Id = m.TypeId; u.Count = 1; u.Managers = 1u << (m.Manager & 3); return; }
    }
  }
  unsigned CategoryFlagsOf(unsigned id)
  {
    int lo = 0, hi = CatRowCount - 1;
    while (lo <= hi)
    {
      int mid = (lo + hi) / 2;
      if (g_CatRows[mid].Id == id) return g_CatRows[mid].Flags;
      if (g_CatRows[mid].Id < id) lo = mid + 1; else hi = mid - 1;
    }
    return 0;
  }
  void BodyMsg(LineOut& L, const Slot& s)
  {
    const MsgRecord& m = s.B.M;
    D& d = L.Dd;
    int row = MsgRowOf(m.TypeId);
    // A private type (its row's flag, its category's, or the listener's own mark): the header and the decoded numbers and
    // class names only, never a String or the raw payload (the listener copied none; this holds even if a record had).
    // A type not in the table (the third privacy round's item 2): the header and its class names only, raw empty (the
    // listener copies its payload for the class-name probe only, and sends none; this holds even if a record had)
    bool priv = m.Private || (row >= 0 && (g_MsgRows[row].Flags & PTM_F_PRIVATE)) ||
      (CategoryFlagsOf(m.CategoryId) & PTM_C_PRIVATE);
    bool notInTable = row < 0;
    KZ(d, "mgr", ManagerName(m.Manager));
    if (m.Manager < M_Count && g_MgrAddress[m.Manager] != m.ManagerAddress)
    {
      g_MgrAddress[m.Manager] = m.ManagerAddress;
      KX(d, "mgr_at", (unsigned __int64)m.ManagerAddress);
    }
    const char* cat = CategoryName(m.CategoryId);
    if (cat && m.CategoryId) KZ(d, "cat", cat);
    else KX(d, "cat", m.CategoryId, 8);
    const char* type = row >= 0 ? g_MsgRows[row].Name : nullptr;
    if (type) KZ(d, "type", type);
    else
    {
      KZ(d, "type", "unknown");
      if (row >= 0 && g_MsgRows[row].Label) KZ(d, "label", g_MsgRows[row].Label);
      NoteUnknownType(m);
    }
    KX(d, "tid", m.TypeId, 8);
    KX(d, "realm", m.Realm, 2);
    KX(d, "size", m.Size);
    int len = m.PayloadLen > MsgPayloadMost ? MsgPayloadMost : m.PayloadLen;
    if (priv)
    {
      KB(d, "private", true);
      KU(d, "kept_bytes", (unsigned __int64)len);   // (its PTM_KEEP bytes' span: the listener copied no more)
      int had = m.TextCount > MsgTexts ? MsgTexts : m.TextCount;
      if (had) KU(d, "texts_dropped", (unsigned __int64)had);   // (a tripwire: the listener copies none for a private type)
    }
    if (m.Discovery && !priv) KB(d, "discovery", true);
    if (!priv)
    {
      K(d, "raw");
      PBytes(L.O, m.Payload, notInTable ? 0 : len);
      if (notInTable && len) KU(d, "raw_dropped", (unsigned __int64)len);   // (a tripwire: the listener sends none)
      int had = m.TextCount > MsgTexts ? MsgTexts : m.TextCount;
      if (notInTable && had) KU(d, "texts_dropped", (unsigned __int64)had);   // (a tripwire: it copies none)
    }
    int texts = priv || notInTable ? 0 : m.TextCount > MsgTexts ? MsgTexts : m.TextCount;
    if (texts)
    {
      Open(d, "s", '{');
      for (int i = 0; i < texts; ++i)
      {
        char key[12];
        Out o{ key, key + sizeof(key) - 1 };
        PS(o, "0x"); PHexDigits(o, m.Texts[i].Offset, 2);
        *o.P = 0;
        KS(d, key, m.Texts[i].Text, m.Texts[i].Len > MsgTextMost ? MsgTextMost : m.Texts[i].Len);
      }
      Close(d, '}');
      bool cut = false;
      for (int i = 0; i < texts; ++i) cut |= m.Texts[i].Trunc != 0;
      if (cut)
      {
        Open(d, "s_cut", '{');
        for (int i = 0; i < texts; ++i)
          if (m.Texts[i].Trunc)
          {
            char key[12];
            Out o{ key, key + sizeof(key) - 1 };
            PS(o, "0x"); PHexDigits(o, m.Texts[i].Offset, 2);
            *o.P = 0;
            KZ(d, key, m.Texts[i].Trunc == 2 ? "fault" : "longer");
          }
        Close(d, '}');
      }
    }
    int objs = m.ObjCount > MsgObjs ? MsgObjs : m.ObjCount;
    if (objs)
    {
      Open(d, "obj", '{');
      for (int i = 0; i < objs; ++i)
      {
        char key[12];
        Out o{ key, key + sizeof(key) - 1 };
        PS(o, "0x"); PHexDigits(o, m.Objs[i].Offset, 2);
        *o.P = 0;
        KS(d, key, m.Objs[i].Name, m.Objs[i].Len > MsgObjMost ? MsgObjMost : m.Objs[i].Len);
      }
      Close(d, '}');
    }
    int decoder = row >= 0 ? g_MsgRows[row].Decoder : m.Decoder;
    if (decoder > 0 && !notInTable) Decode(d, m, decoder, priv);   // (one not in the table: its class names only)
  }
  void BodyCt(LineOut& L, const Slot& s)
  {
    const CtBody& c = s.B.C;
    int len = c.Len > CtMost ? CtMost : c.Len;
    if (s.St.Kind == K_Crash || c.Parts > 1)
    {
      KU(L.Dd, "part", c.Part);
      KU(L.Dd, "parts", c.Parts);
      KX(L.Dd, "id", c.LineId, 8);
    }
    if (c.Type)
      KZ(L.Dd, "lvl", c.Type == 1 ? "warning" : c.Type == 2 ? "error" : c.Type == 3 ? "ok" : "other");
    KS(L.Dd, "text", c.Text, len);
    if (c.Trunc) KB(L.Dd, "cut", true);
  }

  // A record: checked, the state machine run, formatted, then what follows from it
  void FormatRecord(const Slot& s)
  {
    const Stamp& st = s.St;
    int kind = st.Kind;
    unsigned char v = st.Variant;
    if (kind <= K_None || kind >= K_Count || v < V_Generic || v > V_Ct)
    {
      g_Torn.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    if (g_DiskStopped || !g_File.load(std::memory_order_relaxed))
    {
      g_Skipped[kind].fetch_add(1, std::memory_order_relaxed);
      return;
    }
    // Lifeline mode: a line that isn't a priority one isn't written, but the state machine still runs on it (so a
    // mission's start and stop, priority lines made from mission.state, and lv / ms stay right)
    bool skipLine = g_Lifeline && !g_Kinds[kind].Prio;
    if (!skipLine)
      ThreadLine(st.Tid, st.Qpc);

    // Repeats (game messages, CT.log lines, and a sub-level's unload asked again: the streaming update asks every tick
    // while the replay keeps that sub-level, "not done", Util/Hooks.cpp hSubLevelUnload; the first ask is written, the
    // rest counted in a repeat line with the last one's time)
    if (skipLine)
    {
    }
    else if (v == V_Fields && kind == K_SubLevelUnload)
    {
      const Fields& f = s.B.F;
      int count = f.Count > FieldArea / FieldBytes ? FieldArea / FieldBytes : f.Count;
      int from = f.TextFrom <= FieldArea && f.TextFrom >= count * FieldBytes ? f.TextFrom : FieldArea;
      unsigned __int64 h = Fnv(1469598103934665603ull, f.Area, count * FieldBytes);
      h = Fnv(h, f.Area + from, FieldArea - from);
      __int64 container = 0, id = 0;
      RecInt(s, "container", &container);
      RecInt(s, "id", &id);
      char key[48];
      Out o{ key, key + sizeof(key) - 1 };
      PS(o, "container 0x"); PHexDigits(o, (unsigned __int64)container, 0);
      PS(o, " id 0x"); PHexDigits(o, (unsigned __int64)id, 0);
      *o.P = 0;
      if (IsRepeat(kind, h, key, Len(key, 48), st.Qpc))
      {
        g_Suppressed[kind].fetch_add(1, std::memory_order_relaxed);
        return;
      }
    }
    else if (v == V_Msg)
    {
      const MsgRecord& m = s.B.M;
      int len = m.PayloadLen > MsgPayloadMost ? MsgPayloadMost : m.PayloadLen;
      unsigned __int64 h = Fnv(1469598103934665603ull, &m.Manager, 1);
      h = Fnv(h, &m.TypeId, 4);
      h = Fnv(h, m.Payload, len);
      int texts = m.TextCount > MsgTexts ? MsgTexts : m.TextCount;
      for (int i = 0; i < texts; ++i)
        h = Fnv(h, m.Texts[i].Text, m.Texts[i].Len > MsgTextMost ? MsgTextMost : m.Texts[i].Len);
      int row = MsgRowOf(m.TypeId);
      const char* key = row >= 0 && g_MsgRows[row].Name ? g_MsgRows[row].Name : "unknown";
      if (IsRepeat(kind, h, key, Len(key, 48), st.Qpc))
      {
        g_Suppressed[kind].fetch_add(1, std::memory_order_relaxed);
        return;
      }
    }
    else if (v == V_Ct && kind == K_Ct && s.B.C.Parts <= 1)
    {
      const CtBody& c = s.B.C;
      int len = c.Len > CtMost ? CtMost : c.Len;
      unsigned __int64 h = Fnv(1469598103934665603ull, &c.Type, 1);
      h = Fnv(h, c.Text, len);
      if (IsRepeat(kind, h, c.Text, len > 48 ? 48 : len, st.Qpc))
      {
        g_Suppressed[kind].fetch_add(1, std::memory_order_relaxed);
        return;
      }
    }

    // Before the line
    __int64 entity = 0;
    MissionEntry* mission = nullptr;
    __int64 madeQpc = 0;
    double voiceSeconds = -1;
    bool hasName = false;
    switch (kind)
    {
    case K_LevelLoad:
    {
      const char* p; int len; bool cut = false;
      if (RecStr(s, "name", &p, &len, &cut))   // (masked: lv and the summary's "Level now", the fourth round's item 7)
      {
        CopyMasked(g_Level, sizeof(g_Level), p, len, cut);
        g_LevelLen = Len(g_Level, sizeof(g_Level));
      }
      g_FlushPending = true;
      break;
    }
    case K_MissionSeen:
    {
      if (!RecInt(s, "entity", &entity)) break;
      mission = MissionOf(entity, true);
      if (!mission) break;
      if (mission->Gone) { __int64 e = mission->Entity; memset(mission, 0, sizeof(*mission)); mission->Used = true; mission->Entity = e; }
      mission->SeenQpc = st.Qpc;
      const char* p; int len; bool cut = false;
      if (RecStr(s, "name", &p, &len, &cut))   // (masked: its lines, ms and the summary's events, the fourth round's 7)
      {
        CopyMasked(mission->Name, sizeof(mission->Name), p, len, cut);
        mission->NameLen = Len(mission->Name, sizeof(mission->Name));
      }
      __int64 index;
      if (RecInt(s, "index", &index)) mission->Index = index;
      hasName = true;
      break;
    }
    case K_MissionState:
    case K_MissionGone:
    case K_MissionOver:
    case K_MissionAbort:
    case K_MissionWorld:
    {
      if (!RecInt(s, "entity", &entity)) break;
      mission = MissionOf(entity, false);
      if ((kind == K_MissionState || kind == K_MissionGone) && mission && mission->Gone)
      {
        g_Suppressed[kind].fetch_add(1, std::memory_order_relaxed);
        return;
      }
      const char* p; int len;
      hasName = RecStr(s, "name", &p, &len);
      if (kind == K_MissionGone && mission) madeQpc = mission->SeenQpc;
      break;
    }
    case K_FaithSoldier:
    {
      __int64 to = 0;
      if (RecInt(s, "to", &to)) g_StD = to == 0;
      break;
    }
    case K_SpawnerGone:
    {
      if (RecInt(s, "entity", &entity))
      {
        EntityEntry* e = EntityOf(entity, K_SpawnerMade, false);
        if (e) { madeQpc = e->MadeQpc; e->Used = 0; }
      }
      break;
    }
    case K_VoiceEnd:
    {
      __int64 node = 0, slot = 0;
      if (RecInt(s, "node", &node) && RecInt(s, "slot", &slot))
      {
        VoiceEntry* ve = VoiceOf(node, slot, false);
        if (ve && ve->StartQpc) { voiceSeconds = (double)MsOf(st.Qpc - ve->StartQpc) / 1000.0; ve->Used = 0; }
      }
      break;
    }
    default:
      break;
    }

    // The line
    const char* name = g_Kinds[kind].Name;
    if (kind == K_Bundle && v == V_Generic)
    {
      __int64 what = s.B.G.V[0];
      name = what == 0 ? "bundle.register" : what == 1 ? "bundle.load" : what == 2 ? "bundle.unload" : "bundle";
    }
    LineOut L;
    g_Formatting = &s;
    if (skipLine)
    {
      g_Skipped[kind].fetch_add(1, std::memory_order_relaxed);
      L.Ok = false;
    }
    else if (!Begin(L, kind, name, st.Qpc, st.Tid, st.Frame, st.HasPlace != 0, st.Place, false))
    {
      g_Formatting = nullptr;
      return;
    }
    if (L.Ok)
    {
      switch (v)
      {
      case V_Generic: BodyGeneric(L, s); break;
      case V_Raw: BodyRaw(L, s); break;
      case V_Fields: BodyFields(L, s); break;
      case V_Msg: BodyMsg(L, s); break;
      case V_Ct: BodyCt(L, s); break;
      default: break;
      }
    }
    // What the writer adds
    if (L.Ok)
    {
      if (mission && !hasName && mission->NameLen) KS(L.Dd, "name", mission->Name, mission->NameLen);
      if (madeQpc) KT(L.Dd, "made", madeQpc);
      if (voiceSeconds >= 0) KF(L.Dd, "seconds", voiceSeconds, 2);
      if (kind == K_MissionOver && v == V_Generic)
      {
        bool completed = s.B.G.V[1] != 0, aborted = s.B.G.V[2] != 0;
        KZ(L.Dd, "result", completed && aborted ? "both" : completed ? "completed" : aborted ? "aborted" : "neither");
      }
      End(L);
    }
    g_Formatting = nullptr;

    // After the line
    if (g_Kinds[kind].Flush) g_FlushPending = true;
    switch (kind)
    {
    case K_LevelUnload:
      g_Level[0] = 0;
      g_LevelLen = 0;
      break;
    case K_MissionState:
    {
      __int64 running = 0;
      if (!entity || !RecInt(s, "running", &running)) break;
      if (!mission) mission = MissionOf(entity, true);
      if (!mission) break;
      bool now = running != 0;
      if (mission->RunKnown && mission->Running == now) break;
      bool was = mission->RunKnown && mission->Running;
      mission->RunKnown = true;
      mission->Running = now;
      if (now && !was)
      {
        mission->StartQpc = st.Qpc;
        SetRunning(mission->Name, mission->NameLen);
        MissionLine(K_MissionStart, mission, st.Qpc, nullptr);
        NoteMissionEvent(1, mission, st.Qpc);
        ++g_MissionsStarted;
      }
      else if (!now && was)
      {
        MissionLine(K_MissionStop, mission, st.Qpc, nullptr);
        NoteMissionEvent(2, mission, st.Qpc);
        ++g_MissionsStopped;
        mission->StartQpc = 0;
        RunningFromCache();
      }
      break;
    }
    case K_MissionGone:
      if (mission)
      {
        if (mission->Running)
        {
          MissionLine(K_MissionStop, mission, st.Qpc, "gone");
          NoteMissionEvent(2, mission, st.Qpc);
          ++g_MissionsStopped;
          mission->Running = false;
          RunningFromCache();
        }
        mission->Gone = true;
      }
      break;
    case K_MissionOver:
      ++g_MissionsOver;
      NoteMissionEvent(3, mission, st.Qpc);
      break;
    case K_MissionAbort:
      ++g_MissionsAborted;
      NoteMissionEvent(4, mission, st.Qpc);
      break;
    case K_SpawnerMade:
    {
      __int64 e = 0;
      if (RecInt(s, "entity", &e))
      {
        EntityEntry* ee = EntityOf(e, K_SpawnerMade, true);
        if (ee) ee->MadeQpc = st.Qpc;
      }
      break;
    }
    case K_VoiceStart:
    {
      __int64 node = 0, slot = 0;
      if (RecInt(s, "node", &node) && RecInt(s, "slot", &slot))
      {
        VoiceEntry* ve = VoiceOf(node, slot, true);
        if (ve) ve->StartQpc = st.Qpc;
      }
      break;
    }
    case K_Ct:
      if (v == V_Ct && s.B.C.Part <= 1 && StartsWith(s.B.C.Text, s.B.C.Len > CtMost ? CtMost : s.B.C.Len, "Exit:"))
        g_FlushPending = true;
      break;
    case K_Crash:
      ++g_CrashLines;
      if (v == V_Ct && s.B.C.Part <= 1)
        CopyZ(g_Big->LastCrash, sizeof(g_Big->LastCrash), s.B.C.Text, s.B.C.Len > CtMost ? CtMost : s.B.C.Len);
      break;
    case K_UserMark:
    {
      Mark& mk = g_Big->Marks[g_MarkAt];
      mk.Qpc = st.Qpc;
      mk.Number = v == V_Generic ? s.B.G.V[0] : 0;
      g_MarkAt = (g_MarkAt + 1) % MarksMost;
      if (g_MarkCount < MarksMost) ++g_MarkCount;
      break;
    }
    default:
      break;
    }
    MaybeRotate();
  }

  // ---------------------------------------------------------------------------------------------------------------
  // Draining (the writer, holding the token)
  // ---------------------------------------------------------------------------------------------------------------
  int Collect(Ring& r, int ringIndex, BatchItem* items, int at, __int64 now)
  {
    unsigned __int64 tail = r.Tail.load(std::memory_order_relaxed);
    unsigned __int64 head = r.Head.load(std::memory_order_acquire);
    int n = 0;
    unsigned __int64 pos = tail;
    while (pos < head && n < (int)r.Cap)
    {
      Slot& s = r.Slots[pos & r.Mask];
      unsigned __int64 seq = s.Seq.load(std::memory_order_acquire);
      if (seq == pos + 1)
      {
        items[at + n].Qpc = s.St.Qpc;
        items[at + n].Pos = pos;
        items[at + n].RingIndex = ringIndex;
        ++n;
        ++pos;
        continue;
      }
      if (seq == pos)
      {
        // Claimed, not published yet: it waits for the next wake; skipped after StuckMs
        if (!r.StuckSeen || r.StuckPos != pos) { r.StuckSeen = true; r.StuckPos = pos; r.StuckSince = now; break; }
        if (now - r.StuckSince < TicksOfMs(StuckMs)) break;
        unsigned __int64 expected = pos;
        if (s.Seq.compare_exchange_strong(expected, pos + r.Cap, std::memory_order_acq_rel))
        {
          g_LostStuck.fetch_add(1, std::memory_order_relaxed);
          r.StuckSeen = false;
          // Not an item: it's released already. The items before it are released one by one later; the tail moves
          // past it once they are.
          items[at + n].Qpc = 0;
          items[at + n].Pos = pos;
          items[at + n].RingIndex = ringIndex | 0x100;   // a skipped slot: nothing to format
          ++n;
          ++pos;
          continue;
        }
        continue;   // it was published meanwhile: read it again
      }
      break;
    }
    return n;
  }
  void SortBatch(int nMain, int nPrio)
  {
    BatchItem* a = g_Big->Batch;
    BatchItem* b = g_Big->Batch + nMain;
    BatchItem* out = g_Big->Sorted;
    int i = 0, j = 0, k = 0;
    while (i < nMain && j < nPrio)
      out[k++] = (a[i].Qpc <= b[j].Qpc) ? a[i++] : b[j++];
    while (i < nMain) out[k++] = a[i++];
    while (j < nPrio) out[k++] = b[j++];
    // The producers stamp before they claim: small inversions inside each ring
    for (int x = 1; x < k; ++x)
    {
      BatchItem item = out[x];
      int y = x - 1;
      while (y >= 0 && out[y].Qpc > item.Qpc) { out[y + 1] = out[y]; --y; }
      out[y + 1] = item;
    }
  }
  // One batch from both rings, in time order. Returns the lines taken.
  int DrainOnce(__int64 now)
  {
    int nMain = Collect(g_Main, 0, g_Big->Batch, 0, now);
    int nPrio = Collect(g_Prio, 1, g_Big->Batch, nMain, now);
    if (!nMain && !nPrio) return 0;
    unsigned __int64 mainEnd = g_Main.Tail.load(std::memory_order_relaxed) + (unsigned)nMain;
    unsigned __int64 prioEnd = g_Prio.Tail.load(std::memory_order_relaxed) + (unsigned)nPrio;
    SortBatch(nMain, nPrio);
    int total = nMain + nPrio;
    g_InBatch = true;
    for (int i = 0; i < total; ++i)
    {
      BatchItem& item = g_Big->Sorted[i];
      if (item.RingIndex & 0x100) continue;   // skipped as stuck (already released)
      Ring& r = item.RingIndex ? g_Prio : g_Main;
      Slot& s = r.Slots[item.Pos & r.Mask];
      FormatRecord(s);
      s.Seq.store(item.Pos + r.Cap, std::memory_order_release);   // released (formatted, or counted)
    }
    g_InBatch = false;
    g_Main.Tail.store(mainEnd, std::memory_order_release);
    g_Prio.Tail.store(prioEnd, std::memory_order_release);
    return total;
  }
  unsigned __int64 Used(Ring& r)
  {
    return r.Head.load(std::memory_order_relaxed) - r.Tail.load(std::memory_order_relaxed);
  }
  void DrainAll(__int64 now)
  {
    for (int round = 0; round < 8; ++round)
    {
      int n = DrainOnce(now);
      WriteOut();
      MaybeRotate();
      if (!n || (Used(g_Main) * 4 < (unsigned __int64)g_Main.Cap * 3 && Used(g_Prio) * 4 < (unsigned __int64)g_Prio.Cap * 3))
        break;
      now = Qpc();
    }
  }

  // The crash path's and the process end's drain: each ring from its tail, in ring order. A slot the interrupted writer
  // already formatted (released) is skipped; one claimed and never published is counted lost.
  void EmergencyDrain(Ring& r)
  {
    unsigned __int64 tail = r.Tail.load(std::memory_order_relaxed);
    unsigned __int64 head = r.Head.load(std::memory_order_acquire);
    if (head - tail > r.Cap) head = tail + r.Cap;
    for (unsigned __int64 pos = tail; pos < head; ++pos)
    {
      Slot& s = r.Slots[pos & r.Mask];
      unsigned __int64 seq = s.Seq.load(std::memory_order_acquire);
      if (seq == pos + 1)
      {
        if ((const Slot*)g_Formatting == &s)
        {
          // The line the writer was formatting when it stopped (maybe what crashed it): not again
          int kind = s.St.Kind;
          if (kind > K_None && kind < K_Count) g_Lost[kind].fetch_add(1, std::memory_order_relaxed);
        }
        else
          FormatRecord(s);
        s.Seq.store(pos + r.Cap, std::memory_order_release);
        if (BufferBytes - g_BufFilled < LineRoom) WriteOut();
      }
      else if (seq == pos)
      {
        unsigned __int64 expected = pos;
        if (s.Seq.compare_exchange_strong(expected, pos + r.Cap, std::memory_order_acq_rel))
          g_LostStuck.fetch_add(1, std::memory_order_relaxed);
      }
      // else: released already (formatted into the buffer by the writer before it stopped)
    }
    r.Tail.store(head, std::memory_order_release);
  }
  // What a stopped writer held, then the rings. No C runtime, no heap, no new file.
  bool EmergencyWrite()
  {
    HANDLE h = g_File.load(std::memory_order_acquire);
    if (!h || !g_Big) return false;
    g_NoRotate = true;
    if (g_InFlight)
    {
      // A WriteFile was in flight: what of it landed (the file's size against the size before it)
      LARGE_INTEGER size;
      if (GetFileSizeEx(h, &size))
      {
        __int64 landed = size.QuadPart - g_SizeBefore;
        if (landed < 0) landed = 0;
        if (landed > g_InFlightLen) landed = g_InFlightLen;
        g_BufWritten += (LONG)landed;
        g_PartBytes = (unsigned __int64)size.QuadPart;
      }
      else
      {
        DWORD done = 0;
        WriteFile(h, "\n", 1, &done, nullptr);   // the line in flight may have landed in part: it ends here
      }
      g_InFlight = 0;
    }
    if (g_BufWritten > g_BufFilled) g_BufWritten = g_BufFilled;
    g_N = g_NCommitted;                          // a line cut off while being formatted gets its number again
    WriteOut();
    g_BufWritten = g_BufFilled = 0;
    g_InBatch = true;
    EmergencyDrain(g_Prio);
    EmergencyDrain(g_Main);
    g_InBatch = false;
    WriteOut();
    g_NoRotate = false;
    return true;
  }

  // ---------------------------------------------------------------------------------------------------------------
  // The writer's own lines
  // ---------------------------------------------------------------------------------------------------------------
  void PKindCounts(D& d, const char* key, std::atomic<unsigned __int64>* counts)
  {
    Open(d, key, '{');
    for (int k = 1; k < K_Count; ++k)
    {
      unsigned __int64 v = counts[k].load(std::memory_order_relaxed);
      if (v) KU(d, g_Kinds[k].Name, v);
    }
    Close(d, '}');
  }
  const char* TypeNameOf(int index)
  {
    if (index >= 0 && index < MsgRowCount) return g_MsgRows[index].Name ? g_MsgRows[index].Name : g_MsgRows[index].Label;
    return "unknown";
  }
  void MsgTop(D& d, const char* key, int byOutcome, int most)
  {
    // The top types by one outcome (seen, or gated + denied), with their manager
    int picked[20][2];
    int n = 0;
    if (most > 20) most = 20;
    for (int round = 0; round < most; ++round)
    {
      unsigned best = 0;
      int bt = -1, bm = -1;
      for (int t = 0; t < MsgTypesMost; ++t)
        for (int m = 0; m < M_Count; ++m)
        {
          unsigned v = g_Big->MsgCounts[t][m][byOutcome].load(std::memory_order_relaxed);
          if (byOutcome == O_Gated) v += g_Big->MsgCounts[t][m][O_Denied].load(std::memory_order_relaxed);
          if (v <= best) continue;
          bool taken = false;
          for (int p = 0; p < n; ++p) if (picked[p][0] == t && picked[p][1] == m) { taken = true; break; }
          if (taken) continue;
          best = v; bt = t; bm = m;
        }
      if (bt < 0) break;
      picked[n][0] = bt; picked[n][1] = bm; ++n;
    }
    Open(d, key, '[');
    for (int p = 0; p < n; ++p)
    {
      int t = picked[p][0], m = picked[p][1];
      if (p) PC(*d.O, ',');
      PC(*d.O, '{');
      D e{ d.O, true };
      KZ(e, "type", t == MsgTypesMost - 1 ? "unknown" : TypeNameOf(t));
      KZ(e, "mgr", ManagerName(m));
      KU(e, "seen", g_Big->MsgCounts[t][m][O_Seen].load());
      KU(e, "kept", g_Big->MsgCounts[t][m][O_Kept].load());
      KU(e, "gated", g_Big->MsgCounts[t][m][O_Gated].load());
      KU(e, "by_type", g_Big->MsgCounts[t][m][O_GatedType].load());
      KU(e, "by_all", g_Big->MsgCounts[t][m][O_GatedAll].load());
      KU(e, "denied", g_Big->MsgCounts[t][m][O_Denied].load());
      KU(e, "full", g_Big->MsgCounts[t][m][O_Full].load());
      PC(*d.O, '}');
    }
    PC(*d.O, ']');
    d.First = false;
  }
  // Which gate cut how many: per manager in all ("msg_gates": by_type its (type, manager) gate, by_all its manager's
  // 300 a second; gated with neither is a count made without a gate's name), then every (type, manager) a gate cut,
  // the most first, up to most ("msg_gated"; "msg_gated_more": the pairs left out)
  void MsgGated(D& d, int most)
  {
    Open(d, "msg_gates", '{');
    for (int m = 0; m < M_Count; ++m)
    {
      unsigned __int64 g = 0, ty = 0, al = 0;
      for (int t = 0; t < MsgTypesMost; ++t)
      {
        g += g_Big->MsgCounts[t][m][O_Gated].load(std::memory_order_relaxed);
        ty += g_Big->MsgCounts[t][m][O_GatedType].load(std::memory_order_relaxed);
        al += g_Big->MsgCounts[t][m][O_GatedAll].load(std::memory_order_relaxed);
      }
      Open(d, ManagerName(m), '{');
      KU(d, "gated", g); KU(d, "by_type", ty); KU(d, "by_all", al);
      Close(d, '}');
    }
    Close(d, '}');
    Open(d, "msg_gated", '[');
    // (the pairs in the order: gated count down, then type and manager up; each round takes the first pair after the
    // last one taken, so no table is needed; a count that grows meanwhile can at worst leave its pair out of this line)
    unsigned lastBest = 0xFFFFFFFFu;
    int lastT = -1, lastM = -1, n = 0;
    unsigned __int64 more = 0;
    for (;;)
    {
      unsigned best = 0;
      int bt = -1, bm = -1;
      for (int t = 0; t < MsgTypesMost; ++t)
        for (int m = 0; m < M_Count; ++m)
        {
          unsigned v = g_Big->MsgCounts[t][m][O_Gated].load(std::memory_order_relaxed);
          if (!v) continue;
          bool after = v < lastBest || (v == lastBest && (t > lastT || (t == lastT && m > lastM)));
          if (!after) continue;
          if (n >= most) { ++more; continue; }   // (past the list: only counted, in this one last pass)
          if (bt < 0 || v > best) { best = v; bt = t; bm = m; }
        }
      if (bt < 0) break;
      lastBest = best; lastT = bt; lastM = bm;
      if (n) PC(*d.O, ',');
      PC(*d.O, '{');
      D e{ d.O, true };
      KZ(e, "type", bt == MsgTypesMost - 1 ? "unknown" : TypeNameOf(bt));
      KZ(e, "mgr", ManagerName(bm));
      KU(e, "gated", best);
      KU(e, "by_type", g_Big->MsgCounts[bt][bm][O_GatedType].load(std::memory_order_relaxed));
      KU(e, "by_all", g_Big->MsgCounts[bt][bm][O_GatedAll].load(std::memory_order_relaxed));
      PC(*d.O, '}');
      ++n;
    }
    PC(*d.O, ']');
    d.First = false;
    if (more) KU(d, "msg_gated_more", (unsigned __int64)more);
  }
  void MsgTotals(D& d)
  {
    unsigned __int64 tot[O_Count] = {};
    for (int t = 0; t < MsgTypesMost; ++t)
      for (int m = 0; m < M_Count; ++m)
        for (int o = 0; o < O_Count; ++o)
          tot[o] += g_Big->MsgCounts[t][m][o].load(std::memory_order_relaxed);
    Open(d, "msg", '{');
    KU(d, "seen", tot[O_Seen]);
    KU(d, "kept", tot[O_Kept]);
    KU(d, "gated", tot[O_Gated]);
    KU(d, "gated_by_type", tot[O_GatedType]);
    KU(d, "gated_by_all", tot[O_GatedAll]);
    KU(d, "denied", tot[O_Denied]);
    KU(d, "full", tot[O_Full]);
    Close(d, '}');
  }
  void StatsLine(__int64 now)
  {
    LineOut L;
    if (!BeginWriter(L, K_SessionStats)) return;
    D& d = L.Dd;
    KU(d, "lines", g_Lines.load());
    KU(d, "bytes", g_SessionBytes);
    KU(d, "part", (unsigned __int64)g_Part);
    KU(d, "part_bytes", g_PartBytes);
    KB(d, "lifeline", g_Lifeline);
    Open(d, "ring", '{');
    KU(d, "main_used", Used(g_Main));
    KU(d, "main_peak", g_Main.Peak.load());
    KU(d, "prio_used", Used(g_Prio));
    KU(d, "prio_peak", g_Prio.Peak.load());
    Close(d, '}');
    PKindCounts(d, "noted", g_Noted);
    PKindCounts(d, "dropped", g_Dropped);
    PKindCounts(d, "lost", g_Lost);
    KU(d, "lost_stuck", g_LostStuck.load());
    KU(d, "late_lost", g_LateLost.load());   // (of lost_stuck, these are in "lost" by kind too)
    KU(d, "torn", g_Torn.load());
    PKindCounts(d, "suppressed", g_Suppressed);
    PKindCounts(d, "skipped", g_Skipped);
    MsgTotals(d);
    MsgTop(d, "msg_top", O_Seen, 20);
    MsgTop(d, "msg_gated_top", O_Gated, 10);
    MsgGated(d, 48);
    Open(d, "unknown_types", '{');
    for (int i = 0; i < UnknownTypesMost && g_Big->Unknown[i].Count; ++i)
    {
      char key[12];
      Out o{ key, key + sizeof(key) - 1 };
      PS(o, "0x"); PHexDigits(o, g_Big->Unknown[i].Id, 8);
      *o.P = 0;
      KU(d, key, g_Big->Unknown[i].Count);
    }
    Close(d, '}');
    // The note cost: time-stamp counter ticks to ns by the counter's rate against the QPC since the start
    unsigned __int64 samples = g_CostCount.load(), sum = g_CostSum.load(), mx = g_CostMax.load();
    double tscPerNs = 0;
    __int64 qd = now - g_Qpc0;
    if (qd > 0) tscPerNs = (double)(__rdtsc() - g_Tsc0) / ((double)qd * 1e9 / (double)g_Freq);
    Open(d, "note_cost", '{');
    KU(d, "samples", samples);
    if (samples && tscPerNs > 0)
    {
      KF(d, "avg_ns", (double)sum / (double)samples / tscPerNs, 1);
      KF(d, "max_ns", (double)mx / tscPerNs, 1);
    }
    Close(d, '}');
    FILETIME c, e, k, u;
    if (g_WriterThread && GetThreadTimes(g_WriterThread, &c, &e, &k, &u))
    {
      unsigned __int64 t = (((unsigned __int64)k.dwHighDateTime << 32) | k.dwLowDateTime) +
        (((unsigned __int64)u.dwHighDateTime << 32) | u.dwLowDateTime);
      KF(d, "writer_cpu_ms", (double)t / 10000.0, 1);
    }
    KF(d, "write_max_ms", (double)g_WriteMaxTicks * 1000.0 / (double)g_Freq, 2);
    KU(d, "write_errors", g_WriteErrors);
    PROCESS_MEMORY_COUNTERS_EX pm{};
    pm.cb = sizeof(pm);
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    Open(d, "mem", '{');
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof(pm)))
      KU(d, "private_mb", pm.PrivateUsage >> 20);
    if (GlobalMemoryStatusEx(&ms))
    {
      KU(d, "commit_used_mb", (ms.ullTotalPageFile - ms.ullAvailPageFile) >> 20);
      KU(d, "commit_limit_mb", ms.ullTotalPageFile >> 20);
    }
    Close(d, '}');
    KU(d, "disk_free_mb", g_DiskFree >> 20);
    End(L);
  }
  int HistBin(float ms)
  {
    if (!(ms >= 0)) return -1;
    if (ms < 200.f) { int b = (int)(ms * 4.f); return b < 0 ? 0 : b > 799 ? 799 : b; }
    if (ms < 2000.f) { int b = 800 + (int)((ms - 200.f) / 10.f); return b > 979 ? 979 : b; }
    return 980;
  }
  double BinTop(int b) { return b < 800 ? (b + 1) * 0.25 : b < 980 ? 200.0 + (b - 799) * 10.0 : 2000.0; }
  void FrameStatsLine(__int64 now)
  {
    unsigned __int64 count = 0;
    unsigned diff[HistBins];
    for (int b = 0; b < HistBins; ++b)
    {
      unsigned v = g_Big->Hist[b].load(std::memory_order_relaxed);
      diff[b] = v - g_Big->HistLast[b];
      g_Big->HistLast[b] = v;
      count += diff[b];
    }
    float maxMs = BitsFloat(g_HistMaxBits.exchange(0, std::memory_order_relaxed));
    double seconds = (double)MsOf(now - g_LastFrameStats) / 1000.0;
    g_LastFrameStats = now;
    if (!count) return;
    LineOut L;
    if (!BeginWriter(L, K_FrameStats)) return;
    D& d = L.Dd;
    KU(d, "frames", count);
    KF(d, "seconds", seconds, 1);
    if (seconds > 0) KF(d, "fps", (double)count / seconds, 1);
    const double Ps[3] = { 0.50, 0.95, 0.99 };
    const char* const Names[3] = { "p50_ms", "p95_ms", "p99_ms" };
    for (int p = 0; p < 3; ++p)
    {
      unsigned __int64 want = (unsigned __int64)(Ps[p] * (double)count);
      if (want >= count) want = count - 1;
      unsigned __int64 run = 0;
      int b = 0;
      for (; b < HistBins; ++b) { run += diff[b]; if (run > want) break; }
      KF(d, Names[p], BinTop(b < HistBins ? b : HistBins - 1), 2);
    }
    KF(d, "max_ms", maxMs, 2);
    End(L);
  }
  void ClockLine()
  {
    unsigned __int64 now100 = LocalNow100();
    __int64 q = Qpc();
    unsigned __int64 label = WallOf(q);
    LineOut L;
    if (!BeginWriter(L, K_SessionClock)) return;
    K(L.Dd, "wall"); PC(L.O, '"'); PDate(L.O, now100); PC(L.O, '"');
    K(L.Dd, "label_was"); PC(L.O, '"'); PClock(L.O, label); PC(L.O, '"');
    KI_(L.Dd, "diff_ms", ((__int64)now100 - (__int64)label) / 10000);
    End(L);
    // Labels from here go by the clock read now
    g_Wall0 = now100 - Ticks100Of(q - g_Qpc0);
  }
  void SessionSummaryLine(const char* how)
  {
    LineOut L;
    if (!BeginWriter(L, K_SessionSummary)) return;
    D& d = L.Dd;
    KZ(d, "how", how);
    KU(d, "lines", g_Lines.load());
    KU(d, "bytes", g_SessionBytes);
    KU(d, "parts", (unsigned __int64)g_PartCount);
    KB(d, "lifeline", g_Lifeline);
    Open(d, "kinds", '{');
    for (int k = 1; k < K_Count; ++k)
    {
      unsigned __int64 n = g_Noted[k].load(), w = g_Written[k].load(), dr = g_Dropped[k].load(), lo = g_Lost[k].load(),
        su = g_Suppressed[k].load(), sk = g_Skipped[k].load();
      if (!n && !w) continue;
      Open(d, g_Kinds[k].Name, '{');
      KU(d, "noted", n); KU(d, "written", w); KU(d, "dropped", dr); KU(d, "lost", lo); KU(d, "suppressed", su);
      KU(d, "skipped", sk);
      Close(d, '}');
    }
    Close(d, '}');
    KU(d, "lost_stuck", g_LostStuck.load());
    KU(d, "late_lost", g_LateLost.load());   // (of lost_stuck, these are in the kinds' "lost" too)
    KU(d, "torn", g_Torn.load());
    MsgTotals(d);
    MsgGated(d, 200);
    KU(d, "marks", (unsigned __int64)g_Marks.load());
    Open(d, "missions", '{');
    KU(d, "started", g_MissionsStarted); KU(d, "stopped", g_MissionsStopped); KU(d, "over", g_MissionsOver);
    KU(d, "aborted", g_MissionsAborted);
    Close(d, '}');
    KU(d, "loading_screens", g_LoadScreens);
    KU(d, "crash_lines", g_CrashLines);
    // The masks' tables (counts only: what they hold is never written)
    Open(d, "masks", '{');
    KU(d, "personas", (unsigned __int64)PersonasHeld());
    KU(d, "personas_no_slot", g_PersonaFull.load(std::memory_order_relaxed));
    KU(d, "personas_too_short", g_PersonaShort.load(std::memory_order_relaxed));
    KU(d, "personas_rejected", g_PersonaRejected.load(std::memory_order_relaxed));
    KU(d, "personas_cut", g_PersonaCut.load(std::memory_order_relaxed));
    KU(d, "known_folders", (unsigned __int64)g_KnownCount);
    KU(d, "name_spellings", (unsigned __int64)g_NameCount);
    KB(d, "profile", g_Profile[0].Len > 0);
    KB(d, "profile_loose", g_ProfileLoose);
    KB(d, "parent", g_ProfParent[0].Len > 0);
    Close(d, '}');
    End(L);
  }

  // The summary: <name>.summary.txt, through a temp file (the exit path has its own temp name)
  void SummaryText(Out& o, const char* state)
  {
    __int64 now = Qpc();
    PS(o, "Playthrough log summary (rewritten at every flush point)\r\n");
    PS(o, "Session: "); PS(o, g_Session); PS(o, "   Process: "); PU(o, g_Pid); PS(o, "   Build: "); PS(o, g_Build);
    PS(o, "\r\nFile: "); PS(o, g_FileNameUtf8); PS(o, " (parts: "); PU(o, (unsigned __int64)g_PartCount); PS(o, ")\r\n");
    PS(o, "Started: "); PDate(o, g_WallStart); PS(o, "   Now: "); PDate(o, WallOf(now));
    PS(o, " (t = "); PT(o, now); PS(o, " s)\r\nState: "); PS(o, state); PS(o, "\r\n\r\n");
    unsigned __int64 dropped = 0, lost = 0, suppressed = 0, skipped = 0;
    for (int k = 0; k < K_Count; ++k)
    {
      dropped += g_Dropped[k].load(); lost += g_Lost[k].load(); suppressed += g_Suppressed[k].load();
      skipped += g_Skipped[k].load();
    }
    PS(o, "Lines: "); PU(o, g_Lines.load()); PS(o, "   Bytes: "); PU(o, g_SessionBytes);
    PS(o, "\r\nDropped (ring full): "); PU(o, dropped); PS(o, "   Lost: "); PU(o, lost + StuckNotCounted());
    PS(o, "   Repeats left out: "); PU(o, suppressed); PS(o, "   Not written (lifeline / no file): "); PU(o, skipped);
    PS(o, "\r\nLifeline: "); PS(o, g_Lifeline ? "yes (only the priority lines)" : "no");
    PS(o, "   Disk free: "); PU(o, g_DiskFree >> 20); PS(o, " MB\r\n\r\n");
    PS(o, "Level now: "); PS(o, g_LevelLen ? g_Level : "(none)");
    PS(o, "\r\nMission running: "); PS(o, g_RunningLen ? g_Running : "(none)");
    PS(o, "\r\nMissions started: "); PU(o, g_MissionsStarted); PS(o, ", stopped: "); PU(o, g_MissionsStopped);
    PS(o, ", over: "); PU(o, g_MissionsOver); PS(o, ", aborted: "); PU(o, g_MissionsAborted);
    PS(o, "\r\nLoading screens: "); PU(o, g_LoadScreens); PS(o, "   Pauses: "); PU(o, g_Pauses);
    PS(o, "\r\n\r\nLast mission events:\r\n");
    static const char* const What[5] = { "?", "start", "stop", "over", "abort" };
    for (int i = 0; i < g_MissionEventCount; ++i)
    {
      int at = (g_MissionEventAt - g_MissionEventCount + i + MissionEventsMost * 2) % MissionEventsMost;
      const MissionEvent& e = g_Big->MissionEvents[at];
      PS(o, "  t = "); PT(o, e.Qpc); PS(o, "  "); PS(o, What[e.What >= 0 && e.What < 5 ? e.What : 0]); PS(o, "  ");
      for (int c = 0; c < e.NameLen && c < (int)sizeof(e.Name); ++c) PC(o, e.Name[c] >= 0x20 ? e.Name[c] : '?');
      PS(o, "\r\n");
    }
    PS(o, "\r\nMarks:");
    if (!g_MarkCount) PS(o, " none");
    PS(o, "\r\n");
    for (int i = 0; i < g_MarkCount; ++i)
    {
      int at = (g_MarkAt - g_MarkCount + i + MarksMost * 2) % MarksMost;
      PS(o, "  #"); PI(o, g_Big->Marks[at].Number); PS(o, " at t = "); PT(o, g_Big->Marks[at].Qpc);
      PS(o, " ("); PClock(o, WallOf(g_Big->Marks[at].Qpc)); PS(o, ")\r\n");
    }
    PS(o, "\r\nCrash lines: "); PU(o, g_CrashLines);
    if (g_CrashLines) { PS(o, " (the last: "); PS(o, g_Big->LastCrash); PS(o, ")"); }
    PS(o, "\r\n\r\nDropped or lost by kind:");
    bool any = false;
    for (int k = 1; k < K_Count; ++k)
    {
      unsigned __int64 n = g_Dropped[k].load() + g_Lost[k].load();
      if (!n) continue;
      PS(o, any ? ", " : " ");
      PS(o, g_Kinds[k].Name); PC(o, ' '); PU(o, n);
      any = true;
    }
    if (!any) PS(o, " none");
    PS(o, "\r\n");
  }
  void WriteSummary(const char* state, bool exitPath)
  {
    if (!g_Opened.load(std::memory_order_acquire)) return;
    Out o{ g_Big->Summary, g_Big->Summary + sizeof(g_Big->Summary) };
    SummaryText(o, state);
    wchar_t tmp[MAX_PATH], target[MAX_PATH];
    PathOf(tmp, MAX_PATH, exitPath ? L".summary.exit.tmp" : L".summary.tmp");
    PathOf(target, MAX_PATH, L".summary.txt");
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD done = 0;
    WriteFile(h, g_Big->Summary, (DWORD)(o.P - g_Big->Summary), &done, nullptr);
    CloseHandle(h);
    MoveFileExW(tmp, target, MOVEFILE_REPLACE_EXISTING);
  }

  // The header: the first line of every part
  void HeaderLine()
  {
    LineOut L;
    __int64 opened = Qpc();
    float place[3];
    bool has = ReadPlace(place);
    // Part 1's header carries the session's start as its time, so the lines noted before the file opened (the rings
    // held them) follow it in time order; a later part's carries the last line's time ("opened" has the real one)
    if (!Begin(L, K_SessionHeader, g_Kinds[K_SessionHeader].Name, g_Part == 1 ? g_Qpc0 : g_LastQpc, g_WriterTid,
      g_Frame.load(std::memory_order_relaxed), has, place, true, HeaderRoom))
      return;
    D& d = L.Dd;
    KZ(d, "format", "mec-playthrough");
    KU(d, "version", 1);
    KZ(d, "session", g_Session);
    KU(d, "part", (unsigned __int64)g_Part);
    KU(d, "pid", g_Pid);
    K(d, "wall_start"); PC(L.O, '"'); PDate(L.O, g_WallStart); PC(L.O, '"');
    KI_(d, "qpc_freq", g_Freq);
    KZ(d, "folder", g_FolderUtf8);
    KZ(d, "folder_in", g_FolderIn);
    KZ(d, "file", g_FileNameUtf8);
    KT(d, "opened", opened);
    ExeInfo exe{};
    ReadExeInfo(&exe);
    Open(d, "exe", '{');
    KZ(d, "name", g_ExeUtf8);
    KZ(d, "in", g_ExeIn);
    if (exe.Read)
    {
      KX(d, "timestamp", exe.TimeStamp, 8);
      KB(d, "timestamp_known", exe.TimeStamp == 0x5762E3B7);
      KX(d, "size_of_image", exe.SizeOfImage);
    }
    if (exe.HasVersion)
    {
      K(d, "file_version");
      PC(L.O, '"');
      PU(L.O, exe.VersionMs >> 16); PC(L.O, '.'); PU(L.O, exe.VersionMs & 0xFFFF); PC(L.O, '.');
      PU(L.O, exe.VersionLs >> 16); PC(L.O, '.'); PU(L.O, exe.VersionLs & 0xFFFF);
      PC(L.O, '"');
    }
    Close(d, '}');
    Open(d, "dll", '{');
    KZ(d, "name", g_DllUtf8);
    KZ(d, "in", g_DllIn);
    KZ(d, "build", g_Build);
    KU(d, "bytes", g_DllBytes);
    Close(d, '}');
    KB(d, "diagnostics", util::DiagnosticsOn());
    KZ(d, "bundles", util::DiagnosticsOn() ? "made only with Diagnostics on (on now); whether made: the start-up lines" :
      "not hooked (Diagnostics off)");
    KB(d, "quick_start", quick_start::IsOn());
    // config.ini's text as read, masked now (the fourth privacy round's item 3: with the masks' tables of now, a
    // persona learned since the text was read among them)
    {
      const char* raw = g_Big->ConfigRaw[g_ConfigActive.load(std::memory_order_acquire) & 1];
      int n = Len(raw, ConfigMost);
      CopyZ(g_Big->ConfigHeader, ConfigMost + 1, raw, n);
      MaskProfileZ(g_Big->ConfigHeader, ConfigMost, n == ConfigMost);
    }
    K(d, "config");
    PJz(L.O, g_Big->ConfigHeader, ConfigMost);
    // The modules that aren't Windows' own: each its file name and where it is ({name, in}: game, program_files,
    // program_data, profile or other), never its folders (the privacy review of 2026-11-29, item 1)
    Open(d, "modules", '[');
    HMODULE mods[512];
    DWORD needed = 0;
    int shown = 0;
    int winLen = 0;
    while (g_WinDir[winLen]) ++winLen;
    if (K32EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed))
    {
      int count = (int)(needed / sizeof(HMODULE));
      for (int i = 0; i < count && i < 512 && shown < 200; ++i)
      {
        if (L.O.E - L.O.P < 32 * 1024)
        {
          // (the header's room: the rest of the line must fit)
          PC(L.O, ']');
          d.First = false;
          KB(d, "modules_cut", true);
          Open(d, "modules_more", '[');
          break;
        }
        wchar_t path[MAX_PATH];
        DWORD n = GetModuleFileNameW(mods[i], path, MAX_PATH);
        if (!n || n >= MAX_PATH) continue;
        bool system = winLen > 0;
        for (int c = 0; c < winLen && system; ++c)
        {
          wchar_t a = path[c], b = g_WinDir[c];
          if (a >= L'a' && a <= L'z') a = (wchar_t)(a - 32);
          if (b >= L'a' && b <= L'z') b = (wchar_t)(b - 32);
          if (a != b) system = false;
        }
        if (system) continue;
        char utf8[MAX_PATH * 3];
        FileNameUtf8(utf8, sizeof(utf8), path);
        MaskProfileZ(utf8, (int)sizeof(utf8) - 1);
        if (shown) PC(L.O, ',');
        D m{ &L.O, true };
        PC(L.O, '{');
        KZ(m, "name", utf8);
        KZ(m, "in", ModuleClass(path));
        PC(L.O, '}');
        ++shown;
      }
    }
    PC(L.O, ']');
    d.First = false;
    Open(d, "caps", '{');
    KU(d, "part_bytes", g_PartCap);
    KU(d, "session_bytes", g_SessionCap);
    KU(d, "lifeline_free_bytes", g_LifelineFree);
    KU(d, "stop_free_bytes", g_StopFree);
    KU(d, "disk_free_mb", g_DiskFree >> 20);
    Close(d, '}');
    Open(d, "rings", '{');
    KU(d, "main", MainCap); KU(d, "prio", PrioCap); KU(d, "slot_bytes", SlotBytes);
    Close(d, '}');
    Open(d, "table", '{');
    KZ(d, "catalog", PTM_CATALOG_NAME);
    KZ(d, "catalog_sha256_12", PTM_CATALOG_SHA256_12);
    KU(d, "types", (unsigned __int64)MsgRowCount);
    KU(d, "categories", (unsigned __int64)CatRowCount);
    KU(d, "decoders", (unsigned __int64)DecRowCount);
    Close(d, '}');
    Open(d, "labels", '{');
    KZ(d, "level_chain", "GridNode world.yaml 'confirmed'; untested in our code");
    KZ(d, "tod", "GridNode B12 'checked in Ghidra, untested in game'");
    KZ(d, "health", "Bodycam.cpp ReadHealth's read, untested in game");
    KZ(d, "sources", "the 'sources' lines (the first Present and every 60 s) say which hooks and reads are live");
    KZ(d, "private", "msg lines with \"private\":true (the online, account and player-name types: PTM_F_PRIVATE) carry "
      "no String and no raw bytes: the header and their decoder's numbers and class names only; the persona names "
      "some of them carry (PTM_PERSONA) are kept in memory only, to mask them elsewhere (see masks)");
    KZ(d, "paths", "no folder is written: exe, dll and the modules are {name, in} (the file name; in: game, "
      "program_files, program_data, profile or other; a game folder at a drive's or a share's root counts as none), "
      "folder is Cinematic Tools\\Playthrough when the log's folder is exactly that under the game's folder, else its "
      "own name alone, with folder_in its class; the config text, CT.log and [CRASH] lines, message Strings, probed "
      "texts and the writer's own texts (Note and Fields strings, lv, ms, the summary's) have the Windows account's "
      "folder as %USERPROFILE% and any \\Users\\<name>\\ as \\Users\\<user>\\ (and more: see masks); a type not in "
      "the table is read in the listener for its class names only and written as its header and those names (raw "
      "empty, no String); one of no known size with a decoder is copied up to its decoder's end, and one of no known "
      "size and no decoder (PTM_F_NO_LAYOUT) gets its header only: no raw bytes, no probe");
    KZ(d, "masks", "in the config text (as each header is written), CT.log and [CRASH] lines, message Strings, probed "
      "texts and the writer's own texts (Note and Fields strings, lv, ms, the summary's level and missions): the "
      "Windows account's folder as %USERPROFILE%; its Documents, Pictures, Videos, Music, Desktop and Downloads "
      "folders that lie outside it as %DOCUMENTS%, %PICTURES%, %VIDEOS%, %MUSIC%, %DESKTOP%, %DOWNLOADS%; any "
      "\\Users\\<name> or \\Documents and Settings\\<name> and, for a profile outside \\Users\\, the segment after its "
      "parent folder as <user>; the account's names (the profile folder's name, its part before a '.', the Windows "
      "user name, the folder's 8.3 name) as <user>, as a path segment and as a word: one of 6 bytes or more before any "
      "byte that isn't a letter (so a long name that is also an ordinary word is masked as that word), a shorter one "
      "only before a path's or a file's mark (a separator, ':', '_', '-', a digit, a %XX, '.' and a letter or digit: "
      "a short name in prose stays); the local "
      "player's persona names the private NetworkCreatePlayer, ServerPlayerAboutToCreateForConnection and 0x27598960 "
      "messages carry as <persona>, from the moment the first of them arrives (a text masked before that, or a name of "
      "fewer than 3 bytes, isn't: CT.log lines and message Strings are masked as they are made, the writer's texts as "
      "they are written; session.summary's masks say how many); other players' names (a time trial's maker, a rival, "
      "a friend) are not masked; a persona, or a name as a word, cut by a text's cut end from 3 of its bytes; any "
      "ASCII case, %XX decoded, a "
      "separator as \\, /, %5C, %2F, %255C or \\u005c and runs of them");
    KZ(d, "loading_msgs", "loading lines with \"msgs\": the game's own messages say a level loads (ClientStartSingleplayer, "
      "ServerLoadLevel, ServerUnloadLevel, ClientLevelUnload until ClientEnteredIngame / CoreEnteredIngame; 10 s after "
      "a level loaded with no EnteredIngame; 120 s at most): L is set, and hitches say load_msgs; frame.stall and the "
      "writer's priority go by the game's own loading flag and loading screen only (a stall inside such a period is "
      "written, with load_msgs)");
    KZ(d, "gates", "each (type, manager) its own gate (10 a second, bursts of 20; CAP1 1), each manager its own 300 a "
      "second (bursts of 600); session.stats msg_gates / msg_gated say which gate cut how many");
    KZ(d, "ct", "every CT.log line from Init on (the start-up warnings among them), whole up to 4096 characters (longer "
      "than 443: parts {part, parts, id}; over 4096: \"cut\":true); identical one-part lines within 2 s are counted in "
      "repeat lines");
    Close(d, '}');
    End(L);
  }

  // ---------------------------------------------------------------------------------------------------------------
  // Polls (after the first Present only) and the periodic lines
  // ---------------------------------------------------------------------------------------------------------------
  void StateLine(int kind, const char* key, bool v)
  {
    LineOut L;
    if (!BeginWriter(L, kind)) return;
    KB(L.Dd, key, v);
    End(L);
  }
  void Polls(__int64 now)
  {
    bool paused = gamestate::Paused();
    bool loading = gamestate::Loading();
    bool screen = util::hooks::LoadScreenShown();
    g_GameLoading = loading || screen;
    if (!g_PollsKnown || paused != g_PollPaused)
    {
      g_StP = paused;
      if (paused && g_PollsKnown) ++g_Pauses;
      StateLine(K_Pause, "paused", paused);
      g_PollPaused = paused;
    }
    if (!g_PollsKnown || loading != g_PollLoading)
    {
      g_StL = loading || screen || g_MlShown;
      StateLine(K_Loading, "loading", loading);
      g_PollLoading = loading;
    }
    // The messages' loading state (MsgLoad): a line at its start {msgs: true, why, since_s} (L set) and its end {msgs:
    // false, why, seconds, end} (L as the game's own state has it); a period that ran out by time is ended here for the
    // producers too (cleared only while g_MlState is still the value read: a start since then is kept). Its own QPC,
    // read after the state (now is the wake's, before DrainAll: a start in the drain would come after it), and a state
    // that changed between its two reads is left to the next poll (the 2026-11-29 review's nits).
    {
      static const char* const Why[] = { "?", "ClientStartSingleplayer", "ServerLoadLevel", "ServerUnloadLevel",
        "ClientLevelUnload" };
      unsigned state = g_MlState.load(std::memory_order_acquire);
      __int64 since = g_MlSince.load(std::memory_order_relaxed), level = g_MlLevelAt.load(std::memory_order_relaxed);
      __int64 endAt = g_MlEndAt.load(std::memory_order_relaxed);
      bool steady = g_MlState.load(std::memory_order_acquire) == state;
      __int64 at = Qpc();
      int why = steady ? MlWhyOf(state) : 0;
      int expiry = why ? MsgLoadExpiryOf(since, level, at) : 0;
      bool on = why && !expiry;
      if (steady && g_MlShown && (!on || state != g_MlShownState))
      {
        // Its end: by time (the rule's own end), by an EnteredIngame (its message's time), or replaced by a new start
        // since the last poll (at that start)
        const char* how = "ended since the last poll";
        __int64 end = at;
        if (state == g_MlShownState)
        {
          how = expiry == 1 ? "a level loaded, no EnteredIngame in time" : "too long, no end";
          end = expiry == 1 ? level + TicksOfMs(MsLoadAfterLevel) : since + TicksOfMs(MsLoadMost);
        }
        else if (endAt > g_MlShownSince && endAt <= at && (!why || endAt <= since))
        {
          how = "EnteredIngame";
          end = endAt;
        }
        else if (why)
        {
          how = "a new start (ended or replaced since the last poll)";
          if (since > g_MlShownSince && since <= at) end = since;
        }
        g_MlShown = false;
        g_StL = loading || screen;
        LineOut L;
        if (BeginWriter(L, K_Loading))
        {
          KB(L.Dd, "msgs", false);
          KZ(L.Dd, "why", Why[g_MlShownWhy >= ML_StartSingleplayer && g_MlShownWhy <= ML_ClientLevelUnload ? g_MlShownWhy : 0]);
          KF(L.Dd, "seconds", (double)MsOf(end - g_MlShownSince) / 1000.0, 1);
          KZ(L.Dd, "end", how);
          End(L);
        }
      }
      if (why && expiry)
      {
        unsigned expected = state;
        g_MlState.compare_exchange_strong(expected, MlNext(state, 0), std::memory_order_acq_rel, std::memory_order_acquire);
      }
      if (on && !g_MlShown)
      {
        g_MlShown = true;
        g_MlShownState = state;
        g_MlShownSince = since;
        g_MlShownWhy = why;
        g_StL = true;
        LineOut L;
        if (BeginWriter(L, K_Loading))
        {
          KB(L.Dd, "msgs", true);
          KZ(L.Dd, "why", Why[why >= ML_StartSingleplayer && why <= ML_ClientLevelUnload ? why : 0]);
          KF(L.Dd, "since_s", (double)MsOf(at - since) / 1000.0, 3);
          End(L);
        }
      }
      g_StL = loading || screen || g_MlShown;
    }
    if (!g_PollsKnown || screen != g_PollScreen)
    {
      g_StL = loading || screen || g_MlShown;
      if (screen)
      {
        g_ScreenSince = now;
        ++g_LoadScreens;
        StateLine(K_LoadScreenShow, "shown", true);
        g_FlushPending = true;
      }
      else if (g_PollsKnown)
      {
        LineOut L;
        if (BeginWriter(L, K_LoadScreenHide))
        {
          KF(L.Dd, "seconds", (double)MsOf(now - g_ScreenSince) / 1000.0, 1);
          End(L);
        }
      }
      g_PollScreen = screen;
    }
    // The tools' state (amount in steps of 0.05; an amount-only change at most once a second)
    int cam = g_ToolCam.load(std::memory_order_relaxed), replay = g_ToolReplay.load(std::memory_order_relaxed);
    int rain = g_WeatherRain.load(std::memory_order_relaxed), snowy = g_WeatherSnowy.load(std::memory_order_relaxed);
    float amount = BitsFloat(g_WeatherAmountBits.load(std::memory_order_relaxed));
    int amount20 = amount >= 0 && amount <= 100 ? (int)(amount * 20.f + 0.5f) : -1;
    int now5[5] = { cam, replay, rain, snowy, amount20 };
    g_StC = cam == 1;
    g_StR = replay == 1;
    bool onOff = false, amountOnly = false;
    for (int i = 0; i < 5; ++i)
      if (now5[i] != g_LastTools[i]) { if (i == 4) amountOnly = true; else onOff = true; }
    if (onOff || (amountOnly && now - g_LastToolsQpc >= g_Freq))
    {
      LineOut L;
      if (BeginWriter(L, K_Tools))
      {
        D& d = L.Dd;
        if (cam >= 0) KB(d, "free_camera", cam == 1); else { K(d, "free_camera"); PS(L.O, "null"); }
        if (replay >= 0) KB(d, "replay_busy", replay == 1); else { K(d, "replay_busy"); PS(L.O, "null"); }
        if (rain >= 0) KB(d, "rain", rain == 1); else { K(d, "rain"); PS(L.O, "null"); }
        if (snowy >= 0) KB(d, "snowy", snowy == 1); else { K(d, "snowy"); PS(L.O, "null"); }
        if (amount20 >= 0) KF(d, "snow_amount", amount20 / 20.0, 2); else { K(d, "snow_amount"); PS(L.O, "null"); }
        KZ(d, "note", "the tools' own state (their rain and snow, not the game's)");
        End(L);
      }
      for (int i = 0; i < 5; ++i) g_LastTools[i] = now5[i];
      g_LastToolsQpc = now;
    }
    // Stalls: Present, the camera hook, the server tick (each once it has run), not while the game loads (its loading
    // flag or a loading screen: g_GameLoading, not the messages' loading state, which can last 120 s or never end) or
    // is paused, and timed from the end of the last pause or game load at the earliest (whether the server tick runs
    // while paused isn't known: its last beat can be the pause's age). A resume goes by the beat itself. A stall inside
    // a messages' loading period says load_msgs.
    bool busy = g_GameLoading || g_StP;
    if (g_WasBusy && !busy) g_CalmSince = now;
    g_WasBusy = busy;
    static const char* const BeatNames[3] = { "present", "game", "server" };
    __int64 beats[3] = { g_BeatPresent.load(), g_BeatGame.load(), g_BeatServer.load() };
    unsigned frameNow = g_Frame.load(std::memory_order_relaxed);
    for (int b = 0; b < 3; ++b)
    {
      if (!beats[b]) continue;
      __int64 from = beats[b] > g_CalmSince ? beats[b] : g_CalmSince;
      __int64 age = now - from;
      __int64 beatAge = now - beats[b];
      if (!g_Stalled[b] && age > TicksOfMs(StallMs) && !g_GameLoading && !g_StP)
      {
        g_Stalled[b] = true;
        g_StalledAt[b] = beats[b];
        g_StalledFrame[b] = g_BeatFrame[b].load(std::memory_order_relaxed);
        LineOut L;
        if (BeginWriter(L, K_FrameStall))
        {
          KZ(L.Dd, "which", BeatNames[b]);
          KF(L.Dd, "seconds", (double)MsOf(age) / 1000.0, 1);
          KT(L.Dd, "last", beats[b]);
          // (timed from a pause's or a loading screen's end: the beat itself is older)
          if (from != beats[b]) KF(L.Dd, "beat_seconds", (double)MsOf(beatAge) / 1000.0, 1);
          // The camera hook's frames since that beat: going on while Present stopped, the window is hidden or not drawn
          // (the 2026-11-24 run's two Present stops: about 190 a second); none, the game itself stopped
          KU(L.Dd, "game_frames", (unsigned __int64)(unsigned)(frameNow - g_StalledFrame[b]));
          if (g_MlShown) KB(L.Dd, "load_msgs", true);
          End(L);
        }
        g_FlushPending = true;
      }
      else if (g_Stalled[b] && beatAge < TicksOfMs(ResumeMs))
      {
        g_Stalled[b] = false;
        LineOut L;
        if (BeginWriter(L, K_FrameResume))
        {
          KZ(L.Dd, "which", BeatNames[b]);
          KF(L.Dd, "stopped_seconds", (double)MsOf(beats[b] - g_StalledAt[b]) / 1000.0, 1);
          // the camera hook's frames from the stalled beat to the beat this poll saw come back
          KU(L.Dd, "game_frames",
            (unsigned __int64)(unsigned)(g_BeatFrame[b].load(std::memory_order_relaxed) - g_StalledFrame[b]));
          End(L);
        }
      }
    }
    g_PollsKnown = true;
  }
  void FlushPoint(bool fileFlush)
  {
    RepeatLines();
    if (g_StopAsked.load() && !g_StopSummaryDone)
    {
      SessionSummaryLine("exit.stop");
      g_StopSummaryDone = true;
    }
    WriteOut();
    MaybeRotate();
    if (fileFlush)
    {
      HANDLE h = g_File.load(std::memory_order_relaxed);
      if (h) FlushFileBuffers(h);
    }
    WriteSummary(g_StopAsked.load() ? "the tools stopped (exit.stop); the game is closing" : "running", false);
  }
  // Below normal while calm; normal while the game loads (its loading flag or a loading screen; not the messages'
  // loading state) or a ring is a quarter full, and from a producer's boost (AfterPush: a ring half full) until the main
  // ring is under an eighth again
  void AdjustPriority()
  {
    bool busy = g_GameLoading || Used(g_Main) * 4 >= g_Main.Cap || Used(g_Prio) * 4 >= g_Prio.Cap;
    if (!busy && g_Boosted.load(std::memory_order_relaxed) && Used(g_Main) * 8 < g_Main.Cap)
      g_Boosted.store(false, std::memory_order_relaxed);
    int want = busy || g_Boosted.load(std::memory_order_relaxed) ? THREAD_PRIORITY_NORMAL : THREAD_PRIORITY_BELOW_NORMAL;
    if (want != g_WriterPriority)
    {
      SetThreadPriority(g_WriterThread, want);
      g_WriterPriority = want;
    }
  }
  // Without a file (it couldn't be made, or the disk is full): the lines are taken and counted, so the rings don't fill
  void DrainUncounted(__int64 now)
  {
    for (int round = 0; round < 8 && DrainOnce(now); ++round) {}
  }

  typedef HRESULT(WINAPI* tSetThreadDescription)(HANDLE, PCWSTR);
  DWORD WINAPI WriterMain(void*)
  {
    // The thread's name, by GetProcAddress: a static import wouldn't load before Windows 10 1607
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    tSetThreadDescription setName = kernel ? (tSetThreadDescription)GetProcAddress(kernel, "SetThreadDescription") : nullptr;
    if (setName) setName(GetCurrentThread(), L"CT playthrough log");
    AddRole(R_Writer);
    unsigned doneLocal = 0;
    for (;;)
    {
      WaitForSingleObject(g_Wake, WakeMs);
      unsigned asked = g_FlushAsked.load(std::memory_order_acquire);
      if (!g_Presented.load(std::memory_order_acquire))
        continue;   // before the first Present: no file, no polls (the rings hold the lines)
      DWORD expected = 0;
      if (!g_Token.compare_exchange_strong(expected, g_WriterTid))
        continue;   // the crash path drains right now
      __int64 now = Qpc();
      if (!g_OpenTried)
      {
        g_OpenTried = true;
        OpenFirst();
      }
      if (g_File.load(std::memory_order_relaxed) && !g_DiskStopped)
      {
        DrainAll(now);
        Polls(now);
        if (now - g_LastStats >= TicksOfMs(StatsMs))
        {
          g_LastStats = now;
          StatsLine(now);
          FrameStatsLine(now);
          CheckDisk(false);
          g_FlushPending = true;
          g_Stats60 = true;
        }
        if (now - g_LastClock >= TicksOfMs(ClockMs))
        {
          g_LastClock = now;
          ClockLine();
        }
        CheckSessionCap();
        if (g_FlushPending || asked != doneLocal)
        {
          FlushPoint(g_Stats60);
          g_FlushPending = false;
          g_Stats60 = false;
        }
        WriteOut();
        MaybeRotate();
      }
      else
        DrainUncounted(now);
      MailPending();
      g_Token.store(0, std::memory_order_release);
      g_FlushDone.store(asked, std::memory_order_release);
      doneLocal = asked;
      AdjustPriority();
    }
  }

  bool AskFlushAndWait(DWORD ms)
  {
    unsigned mine = g_FlushAsked.fetch_add(1, std::memory_order_acq_rel) + 1;
    SetEvent(g_Wake);
    if (GetCurrentThreadId() == g_WriterTid || !g_Presented.load(std::memory_order_acquire))
      return false;
    ULONGLONG start = GetTickCount64();
    while ((int)(g_FlushDone.load(std::memory_order_acquire) - mine) < 0)
    {
      if (GetTickCount64() - start >= ms)
        return false;
      Sleep(1);
    }
    return true;
  }

  // A small file read whole (config.ini), no C runtime
  int ReadSmallFile(const wchar_t* path, char* out, int most)
  {
    out[0] = 0;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD got = 0;
    if (!ReadFile(h, out, (DWORD)most, &got, nullptr)) got = 0;
    CloseHandle(h);
    out[got] = 0;
    return (int)got;
  }
  // ConfigSaved's line compare: is this line (len bytes at line) in text?
  bool HasLine(const char* text, const char* line, int len)
  {
    const char* p = text;
    while (*p)
    {
      const char* e = p;
      while (*e && *e != '\n') ++e;
      int l = (int)(e - p);
      if (l && p[l - 1] == '\r') --l;
      if (l == len)
      {
        bool same = true;
        for (int i = 0; i < len && same; ++i) same = p[i] == line[i];
        if (same) return true;
      }
      p = *e ? e + 1 : e;
    }
    return false;
  }
  void NoteConfigChanges(const char* from, const char* to, char sign)
  {
    char section[TextMost];
    section[0] = 0;
    const char* p = to;
    int noted = 0;
    while (*p && noted < 64)
    {
      const char* e = p;
      while (*e && *e != '\n') ++e;
      int l = (int)(e - p);
      if (l && p[l - 1] == '\r') --l;
      if (l && p[0] == '[') CopyZ(section, sizeof(section), p, l);
      else if (l && !HasLine(from, p, l))
      {
        char line[TextMost];
        line[0] = sign;
        CopyZ(line + 1, sizeof(line) - 1, p, l);
        impl::Note(K_Config, 0, 0, 0, 0, line, section);
        ++noted;
      }
      p = *e ? e + 1 : e;
    }
  }

  void FieldAdd(Fields& f, const FieldEntry& e)
  {
    if (((int)f.Count + 1) * FieldBytes > (int)f.TextFrom) { f.Cut = 1; return; }
    memcpy(f.Area + f.Count * FieldBytes, &e, sizeof(e));
    ++f.Count;
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// Fields
// ---------------------------------------------------------------------------------------------------------------------
void playlog::FieldsInit(Fields& f)
{
  f.Count = 0;
  f.TextFrom = FieldArea;
  f.Cut = 0;
  f.Pad[0] = f.Pad[1] = f.Pad[2] = 0;
}
void playlog::AddInt(Fields& f, const char* key, __int64 value)
{
  FieldEntry e{ key, value, FT_Int, 0, 0, 0 };
  FieldAdd(f, e);
}
void playlog::AddUint(Fields& f, const char* key, unsigned __int64 value)
{
  FieldEntry e{ key, (__int64)value, FT_Uint, 0, 0, 0 };
  FieldAdd(f, e);
}
void playlog::AddHex(Fields& f, const char* key, unsigned __int64 value)
{
  FieldEntry e{ key, (__int64)value, FT_Hex, 0, 0, 0 };
  FieldAdd(f, e);
}
void playlog::AddBool(Fields& f, const char* key, bool value)
{
  FieldEntry e{ key, value ? 1 : 0, FT_Bool, 0, 0, 0 };
  FieldAdd(f, e);
}
void playlog::AddFloat(Fields& f, const char* key, double value)
{
  FieldEntry e{ key, 0, FT_Float, 0, 0, 0 };
  memcpy(&e.V, &value, 8);
  FieldAdd(f, e);
}
void playlog::AddVec3(Fields& f, const char* key, float x, float y, float z)
{
  FieldEntry e{ key, (__int64)(((unsigned __int64)FloatBits(y) << 32) | FloatBits(x)), FT_Vec3, 0, 0, FloatBits(z) };
  FieldAdd(f, e);
}
void playlog::AddStr(Fields& f, const char* key, const char* text, int most)
{
  if (!text)
  {
    FieldEntry e{ key, 0, FT_Null, 0, 0, 0 };
    FieldAdd(f, e);
    return;
  }
  if (most < 0) most = 0;
  if (most > 400) most = 400;
  int room = (int)f.TextFrom - ((int)f.Count + 1) * FieldBytes;
  if (room < 0) { f.Cut = 1; return; }
  bool cutByRoom = most > room;
  if (cutByRoom) most = room;
  char* at = (char*)f.Area + f.TextFrom - most;
  unsigned char trunc = 0;
  int n = CopyGuarded(at, text, most, &trunc);
  if (n < most && n > 0) memmove(at + (most - n), at, (size_t)n);
  FieldEntry e{ key, 0, FT_Str, trunc, (unsigned short)n, (unsigned)(f.TextFrom - n) };
  f.TextFrom = (unsigned short)(f.TextFrom - n);
  FieldAdd(f, e);
}
void playlog::AddBytes(Fields& f, const char* key, const void* bytes, int size)
{
  if (size < 0) size = 0;
  int room = (int)f.TextFrom - ((int)f.Count + 1) * FieldBytes;
  if (room < 0) { f.Cut = 1; return; }
  unsigned char trunc = 0;
  if (size > room) { size = room; trunc = 1; }
  unsigned char* at = f.Area + f.TextFrom - size;
  int n = CopyBytesGuarded(at, (const unsigned char*)bytes, size);
  if (n < size) { trunc = 2; if (n > 0) memmove(at + (size - n), at, (size_t)n); }
  FieldEntry e{ key, 0, FT_Bytes, trunc, (unsigned short)n, (unsigned)(f.TextFrom - n) };
  f.TextFrom = (unsigned short)(f.TextFrom - n);
  FieldAdd(f, e);
}

// ---------------------------------------------------------------------------------------------------------------------
// Init
// ---------------------------------------------------------------------------------------------------------------------
#ifdef PLAYLOG_HARNESS
namespace
{
  wchar_t g_HarnessFolder[MAX_PATH];
}
void playlog::impl::HarnessSetup(const wchar_t* folder, unsigned __int64 partBytes, unsigned __int64 sessionBytes,
  unsigned __int64 lifelineFreeBytes, unsigned __int64 stopFreeBytes)
{
  g_HarnessFolder[0] = 0;
  if (folder) WCat(g_HarnessFolder, MAX_PATH, folder);
  if (partBytes) g_PartCap = partBytes;
  if (sessionBytes) g_SessionCap = sessionBytes;
  g_LifelineFree = lifelineFreeBytes;
  g_StopFree = stopFreeBytes;
}
void playlog::impl::HarnessCounts(unsigned __int64* noted, unsigned __int64* dropped, unsigned __int64* lost,
  unsigned __int64* suppressed, unsigned __int64* lifelineSkipped, unsigned __int64* lines)
{
  *noted = *dropped = *lost = *suppressed = *lifelineSkipped = 0;
  for (int k = 0; k < K_Count; ++k)
  {
    *noted += g_Noted[k].load(); *dropped += g_Dropped[k].load(); *lost += g_Lost[k].load();
    *suppressed += g_Suppressed[k].load(); *lifelineSkipped += g_Skipped[k].load();
  }
  *lost += StuckNotCounted();
  *lines = g_Lines.load();
}
unsigned __int64 playlog::impl::HarnessBigBytes()
{
  return sizeof(Big);
}
void playlog::impl::HarnessMsgLoadTimes(unsigned afterLevelMs, unsigned mostMs)
{
  if (afterLevelMs) MsLoadAfterLevel = afterLevelMs;
  if (mostMs) MsLoadMost = mostMs;
}
void playlog::impl::HarnessIntervals(unsigned statsMs, unsigned clockMs)
{
  if (statsMs) StatsMs = statsMs;
  if (clockMs) ClockMs = clockMs;
}
HANDLE playlog::impl::HarnessWriter()
{
  return g_WriterThread;
}
void playlog::impl::HarnessStallNext(int kind)
{
  g_HarnessStallKind.store(kind);
}
const char* playlog::impl::HarnessModuleClass(const wchar_t* path)
{
  return path ? ModuleClass(path) : "?";
}
#endif

void playlog::Init(bool on)
{
  if (!on || g_On || g_Big)
    return;
  for (int k = 0; k < K_Count; ++k)
    if (g_Kinds[k].Kind != k)
    {
      util::log::Error("Playthrough log: its kinds table is out of order at %d, so it stays off", k);
      return;
    }
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  g_Freq = f.QuadPart > 0 ? f.QuadPart : 1;
  g_Qpc0 = Qpc();
  g_Tsc0 = __rdtsc();
  g_Wall0 = g_WallStart = LocalNow100();
  g_Pid = GetCurrentProcessId();
  // The session's id: 16 hex digits from its start
  unsigned __int64 h = Fnv(1469598103934665603ull, &g_Qpc0, 8);
  h = Fnv(h, &g_Pid, 4);
  h = Fnv(h, &g_Wall0, 8);
  {
    Out o{ g_Session, g_Session + sizeof(g_Session) - 1 };
    PHexDigits(o, h, 16);
    *o.P = 0;
  }
  // The Windows account's folder, its known folders and the code page's lead bytes for MaskProfile (the privacy
  // reviews of 2026-11-29), and the folders the header's modules are classed by: read once here, before g_On (no
  // thread reads them yet). This is the RunCT thread (Main::Initialize), not DllMain: ReadKnownFolders may load shell32
  // and ole32. A profile that is a drive's root or has no name after its last separator isn't used (the
  // "\Users\<name>" mask still is).
  EnvFolder(L"USERPROFILE", g_ProfileW);
  {
    int n = 0, sep = -1;
    while (g_ProfileW[n]) { if (PathSepW(g_ProfileW[n])) sep = n; ++n; }
    if (sep < 2 || sep >= n - 1) g_ProfileW[0] = 0;
  }
  // The account's other names (the fourth privacy round's item 6 and nit): the Windows user name (%USERNAME%: the
  // profile folder's name can differ from it, "<name>.<DOMAIN>", "<name>.000", a renamed account) and the profile
  // folder's 8.3 name (GetShortPathNameW, the profile folder only; the same name when the volume makes none). Both
  // kernel32, read once here.
  {
    DWORD n = GetEnvironmentVariableW(L"USERNAME", g_UserNameW, MAX_PATH);
    if (!n || n >= MAX_PATH) g_UserNameW[0] = 0;
    g_ShortLeafW[0] = 0;
    if (g_ProfileW[0])
    {
      wchar_t s[MAX_PATH];
      DWORD k = GetShortPathNameW(g_ProfileW, s, MAX_PATH);
      if (k && k < MAX_PATH)
      {
        while (k > 0 && PathSepW(s[k - 1])) s[--k] = 0;
        int leaf = 0;
        for (DWORD c = 0; c < k; ++c)
          if (PathSepW(s[c])) leaf = (int)c + 1;
        WCat(g_ShortLeafW, MAX_PATH, s + leaf);
      }
    }
  }
  SetLeadBytes(CP_ACP);
  ReadKnownFolders();
  SetProfile(g_ProfileW, g_UserNameW, g_ShortLeafW);
  EnvFolder(L"ProgramFiles", g_ProgramFilesW[0]);
  EnvFolder(L"ProgramFiles(x86)", g_ProgramFilesW[1]);
  EnvFolder(L"ProgramW6432", g_ProgramFilesW[2]);
  EnvFolder(L"ProgramData", g_ProgramDataW);
  // The folder, as a full path now (where CT.log's relative path is opened), and the file's name
#ifdef PLAYLOG_HARNESS
  if (g_HarnessFolder[0])
  {
    g_Folder[0] = 0;
    WCat(g_Folder, MAX_PATH, g_HarnessFolder);
  }
  else
#endif
  if (!GetFullPathNameW(L".\\Cinematic Tools\\Playthrough", MAX_PATH, g_Folder, nullptr))
    WCat(g_Folder, MAX_PATH, L".\\Cinematic Tools\\Playthrough");
  g_Parent[0] = 0;
  WCat(g_Parent, MAX_PATH, g_Folder);
  {
    int n = 0;
    while (g_Parent[n]) ++n;
    while (n > 0 && g_Parent[n - 1] != L'\\' && g_Parent[n - 1] != L'/') --n;
    if (n > 0) g_Parent[n - 1] = 0;
  }
  if (!GetFullPathNameW(L".\\Cinematic Tools\\config.ini", MAX_PATH, g_ConfigPath, nullptr))
    WCat(g_ConfigPath, MAX_PATH, L".\\Cinematic Tools\\config.ini");
  {
    FILETIME ft;
    ft.dwLowDateTime = (DWORD)g_Wall0;
    ft.dwHighDateTime = (DWORD)(g_Wall0 >> 32);
    SYSTEMTIME st{};
    FileTimeToSystemTime(&ft, &st);
    g_Stem[0] = 0;
    WCat(g_Stem, 96, L"PT_");
    WCatU(g_Stem, 96, st.wYear, 4); WCat(g_Stem, 96, L"-"); WCatU(g_Stem, 96, st.wMonth, 2); WCat(g_Stem, 96, L"-");
    WCatU(g_Stem, 96, st.wDay, 2); WCat(g_Stem, 96, L"_"); WCatU(g_Stem, 96, st.wHour, 2); WCat(g_Stem, 96, L"-");
    WCatU(g_Stem, 96, st.wMinute, 2); WCat(g_Stem, 96, L"-"); WCatU(g_Stem, 96, st.wSecond, 2); WCat(g_Stem, 96, L"_");
    WCatU(g_Stem, 96, g_Pid, 0);
  }
  if (!GetWindowsDirectoryW(g_WinDir, MAX_PATH)) g_WinDir[0] = 0;
  g_ExeBase = (__int64)GetModuleHandleW(nullptr);
  if (!GetModuleFileNameW(nullptr, g_ExePath, MAX_PATH)) g_ExePath[0] = 0;
  HMODULE self = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
    (LPCWSTR)&playlog::Init, &self) || !GetModuleFileNameW(self, g_DllPath, MAX_PATH))
    g_DllPath[0] = 0;
  // The DLL's own image, for the writer's key check (KeyOk): its base and SizeOfImage from its own PE header
  if (self)
  {
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)self;
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)((const char*)self + dos->e_lfanew);
    if (dos->e_magic == IMAGE_DOS_SIGNATURE && nt->Signature == IMAGE_NT_SIGNATURE)
    {
      g_SelfLo = (__int64)self;
      g_SelfHi = g_SelfLo + (__int64)nt->OptionalHeader.SizeOfImage;
    }
  }
  // The game's folder (the exe's), for the modules' "game" class (a drive's or a share's root is none: InFolderW)
  GameDirOf(g_ExePath, g_GameDirW);
  // The header's exe, DLL and folder (the second privacy review of 2026-11-29, item 5, and its third round's item 1: no
  // folder of theirs, which no mask can tell from one named after the person): the exe and the DLL as the modules are,
  // their file names and location classes; "Cinematic Tools\Playthrough" when the log's folder is exactly that under
  // the game's folder, else its own name alone, and its class. (g_ExePath and g_DllPath stay whole: ReadBuild reads
  // the DLL by its path.)
  FileNameUtf8(g_ExeUtf8, sizeof(g_ExeUtf8), g_ExePath);
  FileNameUtf8(g_DllUtf8, sizeof(g_DllUtf8), g_DllPath);
  g_ExeIn = ModuleClass(g_ExePath);
  g_DllIn = ModuleClass(g_DllPath);
  g_FolderIn = ModuleClass(g_Folder);
  HeaderFolderOf(g_Folder, g_GameDirW, g_FolderUtf8, (int)sizeof(g_FolderUtf8));
  MaskProfileZ(g_FolderUtf8, (int)sizeof(g_FolderUtf8) - 1);   // (a guard only: a folder's name can be the account's)

  // Everything big in one block, top down (MinHook's room near the exe stays free: util::hooks::ReserveSpaceNearGame
  // runs after this)
  g_Big = (Big*)VirtualAlloc(nullptr, sizeof(Big), MEM_RESERVE | MEM_COMMIT | MEM_TOP_DOWN, PAGE_READWRITE);
  if (!g_Big)
  {
    util::log::Error("Playthrough log: its %u KB couldn't be had (error %lu), so it stays off",
      (unsigned)(sizeof(Big) >> 10), GetLastError());
    return;
  }
  g_Main.Slots = g_Big->Main; g_Main.Cap = MainCap; g_Main.Mask = MainCap - 1;
  g_Prio.Slots = g_Big->Prio; g_Prio.Cap = PrioCap; g_Prio.Mask = PrioCap - 1;
  for (unsigned i = 0; i < MainCap; ++i) g_Big->Main[i].Seq.store(i, std::memory_order_relaxed);
  for (unsigned i = 0; i < PrioCap; ++i) g_Big->Prio[i].Seq.store(i, std::memory_order_relaxed);
  g_Main.Head.store(0); g_Main.Tail.store(0); g_Prio.Head.store(0); g_Prio.Tail.store(0);
  // (the header's config text, kept as read: each header masks it as it is written, the fourth round's item 3)
  ReadSmallFile(g_ConfigPath, g_Big->ConfigRaw[0], ConfigMost);
  g_Wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!g_Wake)
  {
    util::log::Error("Playthrough log: no event (error %lu), so it stays off", GetLastError());
    return;
  }
  g_WriterThread = CreateThread(nullptr, 0, WriterMain, nullptr, CREATE_SUSPENDED, &g_WriterTid);
  if (!g_WriterThread)
  {
    util::log::Error("Playthrough log: no writer thread (error %lu), so it stays off", GetLastError());
    return;
  }
  SetThreadPriority(g_WriterThread, THREAD_PRIORITY_BELOW_NORMAL);
  ResumeThread(g_WriterThread);
  g_On = true;
  util::log::Write("Playthrough log: on, session %s", g_Session);
}

// ---------------------------------------------------------------------------------------------------------------------
// Producers
// ---------------------------------------------------------------------------------------------------------------------
void playlog::impl::Note(int kind, __int64 a, __int64 b, __int64 c, __int64 d, const char* s1, const char* s2)
{
  unsigned __int64 at = 0;
  bool sample = CostSample(&at);
  GenericBody g;
  g.V[0] = a; g.V[1] = b; g.V[2] = c; g.V[3] = d;
  g.Len[0] = g.Len[1] = 0;
  g.Trunc[0] = g.Trunc[1] = 0;
  const char* s[2] = { s1, s2 };
  for (int i = 0; i < 2; ++i)
    if (s[i])
    {
      unsigned char trunc = 0;
      g.Len[i] = (unsigned char)CopyGuarded(g.S[i], s[i], TextMost, &trunc);
      g.Trunc[i] = (unsigned char)(Given | trunc);
    }
  Push(kind, V_Generic, &g, (int)sizeof(g));
  if (sample) CostEnd(at);
}
void playlog::impl::NoteRaw(int kind, const void* bytes, int size, __int64 a, __int64 b)
{
  unsigned __int64 at = 0;
  bool sample = CostSample(&at);
  RawBody r;
  r.A = a;
  r.B = b;
  r.Trunc = 0;
  if (size < 0) size = 0;
  if (size > RawMost) { size = RawMost; r.Trunc = 1; }
  int n = CopyBytesGuarded(r.Bytes, (const unsigned char*)bytes, size);
  if (n < size) r.Trunc = 2;
  r.Size = (unsigned short)n;
  Push(kind, V_Raw, &r, (int)(offsetof(RawBody, Bytes) + n));
  if (sample) CostEnd(at);
}
void playlog::impl::NoteFields(int kind, const Fields& f)
{
  unsigned __int64 at = 0;
  bool sample = CostSample(&at);
  Push(kind, V_Fields, &f, (int)sizeof(f));
  if (sample) CostEnd(at);
}
bool playlog::impl::PushMsg(const MsgRecord& r)
{
  unsigned __int64 at = 0;
  bool sample = CostSample(&at);
  bool ok = Push(K_Msg, V_Msg, &r, (int)sizeof(r));
  if (!ok)
    impl::CountMsg(r.TypeIndex, r.Manager, O_Full);
  if (sample) CostEnd(at);
  return ok;
}
void playlog::impl::CountMsg(int typeIndex, int manager, int outcome)
{
  if (!g_Big || manager < 0 || manager >= M_Count || outcome < 0 || outcome >= O_Count) return;
  if (typeIndex < 0 || typeIndex >= MsgTypesMost - 1) typeIndex = MsgTypesMost - 1;
  g_Big->MsgCounts[typeIndex][manager][outcome].fetch_add(1, std::memory_order_relaxed);
  if (outcome == O_GatedType || outcome == O_GatedAll)   // (which gate; O_Gated keeps every gated one)
    g_Big->MsgCounts[typeIndex][manager][O_Gated].fetch_add(1, std::memory_order_relaxed);
  if (outcome == O_Gated || outcome == O_Denied || outcome == O_GatedType || outcome == O_GatedAll)
    g_MsgLeftOut.fetch_add(1, std::memory_order_relaxed);
}
// The messages' loading state (PlaythroughLog.h MsgLoad): atomics only, any game thread, nothing blocks (a change is a
// compare-exchange of g_MlState, tried at most 8 times; one that failed sees the state that won and goes by it). A
// start while on keeps the first start (one that has run out by time is replaced, a state the writer cleared meanwhile
// started again); ML_LevelLoaded only marks the time inside a period that is on; ML_InGame ends it, its time kept for
// the end line's seconds.
void playlog::impl::MsgLoad(int what)
{
  __int64 now = Qpc();
  unsigned cur = g_MlState.load(std::memory_order_acquire);
  if (what == ML_LevelLoaded)
  {
    if (MlWhyOf(cur) && !MsgLoadExpiry(now)) g_MlLevelAt.store(now, std::memory_order_relaxed);
    return;
  }
  bool start = what >= ML_StartSingleplayer && what <= ML_ClientLevelUnload;
  if (!start && what != ML_InGame)
    return;
  for (int tries = 0; tries < 8; ++tries)
  {
    if (!start)
    {
      if (!MlWhyOf(cur)) return;
      g_MlEndAt.store(now, std::memory_order_relaxed);
    }
    else
    {
      if (MlWhyOf(cur) && !MsgLoadExpiry(now)) return;
      // (the times first, then the start (a release): a reader that sees the start sees its times; two starts at once
      // both write nearly the same time)
      g_MlSince.store(now, std::memory_order_relaxed);
      g_MlLevelAt.store(0, std::memory_order_relaxed);
    }
    if (g_MlState.compare_exchange_strong(cur, MlNext(cur, start ? what : 0), std::memory_order_acq_rel,
        std::memory_order_acquire))
      return;
  }
}
bool playlog::impl::MsgLoading()
{
  if (!MlWhyOf(g_MlState.load(std::memory_order_acquire))) return false;
  return !MsgLoadExpiry(Qpc());
}
#ifdef PLAYLOG_HARNESS
// MaskProfile's tables from another profile folder, user name and 8.3 name (the harness's mask cases; a profile of
// nullptr: the real ones again)
void playlog::impl::HarnessMaskProfileAs(const wchar_t* profile, const wchar_t* user, const wchar_t* shortLeaf)
{
  if (profile) SetProfile(profile, user, shortLeaf);
  else SetProfile(g_ProfileW, g_UserNameW, g_ShortLeafW);
}
void playlog::impl::HarnessKnownFoldersAs(const wchar_t* const* folders)
{
  for (int i = 0; i < KnownMost; ++i)
  {
    const wchar_t* w = folders ? folders[i] : g_KnownRealW[i];
    g_KnownW[i][0] = 0;
    if (w) WCat(g_KnownW[i], MAX_PATH, w);
  }
  SetKnownMasks();
}
void playlog::impl::HarnessDbcsAs(unsigned codePage)
{
  SetLeadBytes(codePage ? codePage : CP_ACP);
}
const char* playlog::impl::HarnessHeaderFolder(const wchar_t* exePath, const wchar_t* folder, char* out, int size)
{
  wchar_t dir[MAX_PATH];
  GameDirOf(exePath, dir);
  HeaderFolderOf(folder, dir, out, size);
  MaskProfileZ(out, size - 1);
  return ModuleClassIn(folder, dir);
}
const char* playlog::impl::HarnessModuleClassIn(const wchar_t* path, const wchar_t* gameDir)
{
  return ModuleClassIn(path, gameDir);
}
int playlog::impl::HarnessMaskStream(const char* text, int len, char* out, int cap, bool endCut)
{
  CrashWindow w = { out, 0, cap, 0, 0, 1 << 30, 0, false };
  MaskStream(text, len, endCut, w);
  return w.At;
}
#endif
int playlog::impl::MaskProfile(char* text, int len, int cap, bool* cut, bool endCut)
{
  bool dummy = false;
  return MaskProfileIn(text, len, cap, cut ? cut : &dummy, endCut);
}
void playlog::impl::AddPersona(const char* text, int len)
{
  AddPersonaIn(text, len);
}
void playlog::impl::MirrorCt(const char* type, const char* format, va_list args)
{
  if (!format || GetCurrentThreadId() == g_WriterTid)
    return;   // (the writer never logs: a guard)
  unsigned __int64 at = 0;
  bool sample = CostSample(&at);
  unsigned char typeCode = 4;
  if (!type || !type[0]) typeCode = 0;
  else if (StrEq(type, "[WARNING] ")) typeCode = 1;
  else if (StrEq(type, "[ERROR] ")) typeCode = 2;
  else if (StrEq(type, "[OK] ")) typeCode = 3;
  // The whole line (up to CtLineMost characters), then into the ring in parts of CtMost
  char text[CtLineMost + 1];
  va_list copy;
  va_copy(copy, args);
  // (plain vsnprintf, as Log.cpp's: the _s kind refuses some formats that vfprintf prints, and a refusal ends the game)
  int n = vsnprintf(text, sizeof(text), format, copy);
  va_end(copy);
  text[sizeof(text) - 1] = 0;
  unsigned char trunc = 0;
  if (n < 0) { n = Len(text, CtLineMost); trunc = 1; }
  else if (n > CtLineMost) { n = CtLineMost; trunc = 1; }
  // A trailing line end (some lines carry their own) is left out
  while (n > 0 && (text[n - 1] == '\n' || text[n - 1] == '\r')) --n;
  // The Windows account's folder masked before the split (the privacy review of 2026-11-29, item 6: no line of the
  // tools' has a full path today; one that ever does can't carry the account's name). Plain loops, nothing blocks. A
  // line cut at CtLineMost has a persona or a name cut by that end masked too (the fourth round's items 1 and 4).
  {
    bool cut = false;
    n = MaskProfileIn(text, n, CtLineMost, &cut, trunc != 0);
    if (cut) trunc = 1;
  }
  int parts = n > CtMost ? (n + CtMost - 1) / CtMost : 1;
  unsigned id = (unsigned)Fnv(1469598103934665603ull, text, n);
  CtBody c;
  for (int p = 0; p < parts; ++p)
  {
    int from = p * CtMost, len = n - from;
    if (len > CtMost) len = CtMost;
    if (len < 0) len = 0;
    c.Type = typeCode;
    c.Trunc = trunc;
    c.Part = (unsigned short)(parts > 1 ? p + 1 : 0);
    c.Parts = (unsigned short)(parts > 1 ? parts : 0);
    c.LineId = id;
    memcpy(c.Text, text + from, (size_t)len);
    c.Text[len] = 0;
    c.Len = (unsigned short)len;
    Push(K_Ct, V_Ct, &c, (int)(offsetof(CtBody, Text) + len + 1));
  }
  if (sample) CostEnd(at);
}
void playlog::impl::Urgent()
{
  if (g_Wake) SetEvent(g_Wake);
}
void playlog::impl::CrashLine(const char* text)
{
  // Straight into priority slots (no large stack buffer: after a stack overflow this runs on the faulting thread).
  // Masked as MaskProfileIn masks a CT.log line (the third privacy round's nit c), read from the text by MaskStream:
  // once for the masked length and the line's id, then once per part, straight into its slot (a path cut by a part's
  // end is masked whole). A text read to CrashReadMost, or masked past CrashMost, is cut: every part says so (Trunc,
  // "cut":true, as a CT.log line's parts do: the fourth round's nit), and a persona or a name cut by the first is
  // masked.
  if (!text || !g_Big) return;
  int len = 0;
  while (len < CrashReadMost && text[len]) ++len;
  bool endCut = len == CrashReadMost;
  CrashWindow all = { nullptr, 0, 0, 0, CrashMost, CrashMost, 1469598103934665603ull, false };
  bool whole = MaskStream(text, len, endCut, all) && !all.Cut;
  unsigned char trunc = endCut || !whole ? 1 : 0;
  int total = all.At;
  int parts = total ? (total + CtMost - 1) / CtMost : 1;
  unsigned id = (unsigned)all.Hash;
  for (int p = 0; p < parts; ++p)
  {
    g_Noted[K_Crash].fetch_add(1, std::memory_order_relaxed);
    Stamp st;
    MakeStamp(st, K_Crash, V_Ct);
    unsigned __int64 pos;
    Slot* s = Claim(g_Prio, pos);
    if (!s) { g_Dropped[K_Crash].fetch_add(1, std::memory_order_relaxed); continue; }
    s->St = st;
    int from = p * CtMost, n = total - from;
    if (n > CtMost) n = CtMost;
    if (n < 0) n = 0;
    CrashWindow part = { s->B.C.Text, from, from + n, 0, 0, from + n, 0, false };
    MaskStream(text, len, endCut, part);
    if (part.At - from < n) n = part.At > from ? part.At - from : 0;   // (a persona added since: never a stale byte)
    s->B.C.Text[n] = 0;
    s->B.C.Len = (unsigned short)n;
    s->B.C.Type = 0;
    s->B.C.Trunc = trunc;
    s->B.C.Part = (unsigned short)(p + 1);
    s->B.C.Parts = (unsigned short)parts;
    s->B.C.LineId = id;
    if (!Publish(s, pos))
    {
      g_Lost[K_Crash].fetch_add(1, std::memory_order_relaxed);
      g_LateLost.fetch_add(1, std::memory_order_relaxed);   // (in g_LostStuck too: see Push)
      continue;
    }
    AfterPush(g_Prio, pos);
  }
}
void playlog::impl::CrashFlush(DWORD ms)
{
  if (!g_Big || !g_File.load(std::memory_order_acquire))
    return;   // no file yet: nothing can be written (CrashFilter is set at the first Present anyway)
  DWORD me = GetCurrentThreadId();
  if (me != g_WriterTid && AskFlushAndWait(ms))
    return;
  // The writer didn't write them in time (stuck, dead, or the crash is on it): written here when the token can be had
  DWORD expected = 0;
  bool took = g_Token.compare_exchange_strong(expected, me);
  // An accepted change from review 07 item 9 (files review 04 item 11): when the writer still holds the token after
  // the wait, nothing is written here (review 07 had the crash path write its own lines then). Only a writer stuck in
  // WriteFile or on the loader lock holds it that long, and writing without the token would share the writer's buffer
  // and offsets with it.
  if (!took && expected != me)
    return;   // the writer drains right now: they're written by it
  EmergencyWrite();
  if (took)
    g_Token.store(0, std::memory_order_release);
}
void playlog::impl::Flush(DWORD ms)
{
  if (!g_Big) return;
  AskFlushAndWait(ms);
}
void playlog::impl::Stop(DWORD ms)
{
  if (!g_Big) return;
  g_StopAsked.store(true);
  GenericBody g;
  memset(&g, 0, sizeof(g));
  Push(K_ExitStop, V_Generic, &g, (int)sizeof(g));
  AskFlushAndWait(ms);
  unsigned __int64 dropped = StuckNotCounted(), suppressed = 0;
  for (int k = 0; k < K_Count; ++k)
  {
    dropped += g_Dropped[k].load() + g_Lost[k].load();
    suppressed += g_Suppressed[k].load();
  }
  util::log::Write("Playthrough log: %llu lines, %llu dropped, %llu suppressed", g_Lines.load(), dropped, suppressed);
}
void playlog::impl::OnProcessExit()
{
  if (!g_Big) return;
  // Every other thread is gone: the token is taken by force
  g_Token.store(GetCurrentThreadId(), std::memory_order_release);
  g_Exiting = true;
  char text[200];
  Out o{ text, text + sizeof(text) - 1 };
  if (!g_File.load(std::memory_order_acquire))
  {
    // No file was made (no frame was shown: the first start of a double start): none is made now
    PS(o, "Playthrough log: no file (the game showed no frame), ");
    PU(o, g_Noted[K_Ct].load());
    PS(o, " CT.log lines were noted");
    *o.P = 0;
    util::log::ExitNote(text);
    return;
  }
  g_EndHow = "exit.process";
  // The lines first (to the open file: no heap), then the files that have to be made (CreateFileW uses the heap)
  EmergencyWrite();
  RepeatLines();
  {
    LineOut L;
    if (BeginWriter(L, K_ExitProcess)) { KZ(L.Dd, "text", "the process is ending (DllMain)"); End(L); }
  }
  SessionSummaryLine("exit.process");
  WriteOut();
  WriteSummary("ended (exit.process)", true);
  IndexEvent("session.end");
  for (int i = 0; i < g_PartCount; ++i)
    CloseHandle(g_Parts[i]);
  g_File.store(nullptr, std::memory_order_release);
  unsigned __int64 dropped = StuckNotCounted(), suppressed = 0;
  for (int k = 0; k < K_Count; ++k)
  {
    dropped += g_Dropped[k].load() + g_Lost[k].load();
    suppressed += g_Suppressed[k].load();
  }
  PS(o, "Playthrough log: ");
  PU(o, g_Lines.load());
  PS(o, " lines, ");
  PU(o, dropped);
  PS(o, " dropped, ");
  PU(o, suppressed);
  PS(o, " suppressed (the process is ending)");
  *o.P = 0;
  util::log::ExitNote(text);
}
void playlog::impl::ConfigSaved()
{
  if (!g_Big) return;
  // The new text, as read, into the buffer that isn't the current one (a header reads only the current one); then the
  // current text and the new one each masked now, with the same tables, and their lines compared (the fourth privacy
  // round's item 3: the current one masked at Init or at the last save, before a persona arrived, against the new one
  // masked with it made an unchanged line holding it a '+' and a '-' line, the '-' line with the persona as it is)
  int active = g_ConfigActive.load(std::memory_order_acquire) & 1;
  ReadSmallFile(g_ConfigPath, g_Big->ConfigRaw[1 - active], ConfigMost);
  const char* raw[2] = { g_Big->ConfigRaw[active], g_Big->ConfigRaw[1 - active] };
  char* masked[2] = { g_Big->ConfigOld, g_Big->ConfigNew };
  for (int i = 0; i < 2; ++i)
  {
    int n = Len(raw[i], ConfigMost);
    CopyZ(masked[i], ConfigMost + 1, raw[i], n);
    MaskProfileZ(masked[i], ConfigMost, n == ConfigMost);
  }
  NoteConfigChanges(g_Big->ConfigOld, g_Big->ConfigNew, '+');
  NoteConfigChanges(g_Big->ConfigNew, g_Big->ConfigOld, '-');
  g_ConfigActive.store(1 - active, std::memory_order_release);
}
void playlog::impl::DrawStatus()
{
  if (!g_Big) return;
  unsigned __int64 dropped = StuckNotCounted(), suppressed = 0;
  for (int k = 0; k < K_Count; ++k)
  {
    dropped += g_Dropped[k].load(std::memory_order_relaxed) + g_Lost[k].load(std::memory_order_relaxed);
    suppressed += g_Suppressed[k].load(std::memory_order_relaxed);
  }
  suppressed += g_MsgLeftOut.load(std::memory_order_relaxed);   // messages the listener's gates and deny list left out
  if (g_Opened.load(std::memory_order_acquire))
    ImGui::Text("Playthrough log: on, %s (part %d), %llu lines, %llu dropped, %llu suppressed", g_FileNameUtf8,
      g_PartNow.load(std::memory_order_relaxed), g_Lines.load(std::memory_order_relaxed), dropped, suppressed);
  else
    ImGui::Text("Playthrough log: on, no file yet (it opens at the first frame), %llu dropped", dropped);
  if (ImGui::Button("Mark this moment##playlog"))
  {
    int n = g_Marks.fetch_add(1) + 1;
    impl::Note(K_UserMark, n, 0, 0, 0, nullptr, nullptr);
    util::log::Write("Playthrough log: mark #%d", n);
    impl::Urgent();
  }
}
void playlog::impl::StampGameFrame(const float* place3)
{
  AddRole(R_Game);
  unsigned frame = g_Frame.fetch_add(1, std::memory_order_relaxed) + 1;
  PublishPlace(place3);
  g_BeatFrame[1].store(frame, std::memory_order_relaxed);
  g_BeatGame.store(Qpc(), std::memory_order_relaxed);
}
void playlog::impl::StampServer()
{
  AddRole(R_Server);
  g_BeatFrame[2].store(g_Frame.load(std::memory_order_relaxed), std::memory_order_relaxed);
  g_BeatServer.store(Qpc(), std::memory_order_relaxed);
}
void playlog::impl::StampPresent(float ms)
{
  AddRole(R_Render);
  g_BeatFrame[0].store(g_Frame.load(std::memory_order_relaxed), std::memory_order_relaxed);
  g_BeatPresent.store(Qpc(), std::memory_order_relaxed);
  if (!g_Presented.load(std::memory_order_relaxed))
  {
    // gamestate's code check runs on its first call and may write a CT.log warning then: made here, on the render
    // thread, before the writer polls (the writer never logs: files review 04 item 7)
    gamestate::Paused();
    gamestate::Loading();
    g_Presented.store(true, std::memory_order_release);
    if (g_Wake) SetEvent(g_Wake);
  }
  int bin = HistBin(ms);
  if (bin >= 0 && g_Big)
  {
    g_Big->Hist[bin].fetch_add(1, std::memory_order_relaxed);
    g_HistFrames.fetch_add(1, std::memory_order_relaxed);
    unsigned bits = FloatBits(ms), mx = g_HistMaxBits.load(std::memory_order_relaxed);
    // (positive floats compare as their bits)
    while (bits > mx && !g_HistMaxBits.compare_exchange_weak(mx, bits, std::memory_order_relaxed)) {}
  }
  if (g_MailState.load(std::memory_order_acquire) == 2)
  {
    util::log::Write("%s", g_MailText);
    g_MailState.store(0, std::memory_order_release);
  }
}
void playlog::impl::SetTools(bool cameraOn, bool replayBusy)
{
  g_ToolCam.store(cameraOn ? 1 : 0, std::memory_order_relaxed);
  g_ToolReplay.store(replayBusy ? 1 : 0, std::memory_order_relaxed);
}
void playlog::impl::SetWeather(bool rainOn, bool snowy, float snowAmount)
{
  g_WeatherRain.store(rainOn ? 1 : 0, std::memory_order_relaxed);
  g_WeatherSnowy.store(snowy ? 1 : 0, std::memory_order_relaxed);
  g_WeatherAmountBits.store(FloatBits(snowAmount), std::memory_order_relaxed);
}
bool playlog::Presented()
{
  return g_Presented.load(std::memory_order_acquire);
}
unsigned playlog::Frame()
{
  return g_Frame.load(std::memory_order_relaxed);
}
