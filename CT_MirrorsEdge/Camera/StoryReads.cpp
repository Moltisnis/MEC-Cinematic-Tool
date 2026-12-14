#include "StoryReads.h"
#include "ReplayAssetLog.h"
#include "../Main.h"
#include "../Util/Util.h"
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

// See StoryReads.h. The game's code, read in GameImage_2026-11-15 (Spawn_All_2026-11-22\decompile_research / _design /
// _skeptic, re-read when these arrays were made): none of these sites is hooked by the tools.
namespace
{
  // The progression manager: the lookup 0x1439DA880 (key u32 [flag + 0x10], n u32 [mgr + 0x28], buckets [mgr + 0x20], key %
  // n; a node: key u32 + 0, next + 0x28, value i32 + 0x18, its flag data + 0x10), the lookup by hash 0x1439DA170, the flag
  // entity's ReadValue (0x143A751B0: [0x14257C9D8], then 0x1439DA880), the manager's constructor (its vtable 0x141C64B90,
  // settings + 0x20 -> + 8, the global published), its destructor (the global cleared first), Reset holding the lock + 0x78,
  // the load state + 0x2B8 going 2 -> 3 when the save is applied, buckets[n] = ~0 (the end sentinel)
  const BYTE LookupBytes[] = { 0x48, 0x83, 0xEC, 0x18, 0x49, 0x89, 0xC9, 0x48, 0x85, 0xD2, 0x74, 0x61, 0x44, 0x8B, 0x42, 0x10,
    0x44, 0x8B, 0x51, 0x28, 0x4C, 0x8B, 0x59, 0x20, 0x31, 0xD2, 0x44, 0x89, 0xC0, 0x41, 0xF7, 0xF2,
    0x49, 0x8B, 0x04, 0xD3, 0x49, 0x8D, 0x0C, 0xD3, 0x48, 0x85, 0xC0, 0x74, 0x0E, 0x44, 0x3B, 0x00,
    0x74, 0x11, 0x48, 0x8B, 0x40, 0x28, 0x48, 0x85, 0xC0, 0x75, 0xF2 };   // 0x1439DA880
  const BYTE FindBytes[] = { 0x48, 0x83, 0xEC, 0x18, 0x44, 0x8B, 0x51, 0x28, 0x4C, 0x8B, 0x59, 0x20, 0x41, 0x89, 0xD0, 0x31,
    0xD2, 0x44, 0x89, 0xC0, 0x49, 0x89, 0xC9, 0x41, 0xF7, 0xF2, 0x49, 0x8B, 0x04, 0xD3, 0x49, 0x8D,
    0x0C, 0xD3, 0x48, 0x85, 0xC0, 0x74, 0x0E, 0x44, 0x3B, 0x00, 0x74, 0x11, 0x48, 0x8B, 0x40, 0x28,
    0x48, 0x85, 0xC0, 0x75, 0xF2 };   // 0x1439DA170
  const BYTE ReadValueBytes[] = { 0x48, 0x83, 0xBF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x75, 0x25, 0x48, 0x8B, 0x47, 0x28, 0x8B, 0x50,
    0x34, 0x85, 0xD2, 0x75, 0x07, 0x48, 0x8B, 0x40, 0x28, 0xEB, 0x0D };   // 0x143A751B0
  const BYTE ReadValueCallBytes[] = { 0x48, 0x8B, 0x0D, 0xEB, 0x77, 0xB0, 0xFE, 0xE8, 0x8E, 0x56, 0xF6, 0xFF };   // 0x143A751E6
  const BYTE CtorVtableBytes[] = { 0x48, 0x8D, 0x05, 0x21, 0x20, 0x29, 0xFE, 0x48, 0x89, 0x01 };   // 0x1439D2B68
  const BYTE CtorSettingsBytes[] = { 0x48, 0x8B, 0x40, 0x20, 0x48, 0x89, 0x43, 0x08, 0x48, 0x89, 0x7B, 0x10, 0xC7, 0x43, 0x30, 0x00,
    0x00, 0x80, 0x3F };   // 0x1439D2B98
  const BYTE CtorPublishBytes[] = { 0x48, 0x89, 0x1D, 0x3E, 0x9C, 0xBA, 0xFE, 0x31, 0xD2, 0x48, 0x89, 0xD9, 0xE8, 0x5C, 0x7F, 0x00,
    0x00 };   // 0x1439D2D93
  const BYTE DtorClearBytes[] = { 0x48, 0x8D, 0x05, 0xBE, 0x11, 0x29, 0xFE, 0x48, 0x89, 0x01, 0x48, 0xC7, 0x05, 0xF8, 0x8F, 0xBA,
    0xFE, 0x00, 0x00, 0x00, 0x00 };   // 0x1439D39CB
  const BYTE ResetLockBytes[] = { 0x48, 0x89, 0xCF, 0x48, 0x8D, 0x59, 0x78, 0x48, 0x89, 0x5D, 0x7F, 0x48, 0x89, 0xD9, 0xFF, 0x15,
    0xB8, 0xA3, 0xE3, 0x00 };   // 0x1439DAD2C
  const BYTE LoadStateBytes[] = { 0x83, 0xBE, 0xB8, 0x02, 0x00, 0x00, 0x02, 0x75, 0x12, 0x48, 0x89, 0xF1, 0xE8, 0x4A, 0x89, 0xFF,
    0xFF, 0xC7, 0x86, 0xB8, 0x02, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00 };   // 0x1439E2F05
  const BYTE SentinelBytes[] = { 0x31, 0xD2, 0x49, 0x89, 0xD8, 0x48, 0x89, 0xC1, 0x49, 0x89, 0xC6, 0xE8, 0x86, 0x9D, 0xBA, 0x00,
    0x45, 0x31, 0xD2, 0x4A, 0xC7, 0x04, 0x33, 0xFF, 0xFF, 0xFF, 0xFF };   // 0x1430DE9B6
  // The sub-levels: the handle's is-in 0x143363E60 (its object at + 0x58), its index 0x1432F0A20 (u16 + 0xC, none: ~0), the
  // in test 0x1432F37E0 (state + 8 == 3, or 2 without + 0x6C bit 0), the sub-level object's vtable 0x141B42E38 (0x14333B137),
  // the ServerSubLevelEntity's vtables 0x141B47BC0 / 0x141B47C78 (0x14335CE66), its world-attached bit + 0x120 bit 0 (the
  // listener at + 0x48: slot 6 0x143364820 sets it, or byte [rbx + 0xD8], 1 at 0x143364883, as it attaches the world; slot 2
  // 0x143365B50 clears it, and byte [rcx + 0xD8], 0xFE, once the world is removed; the game tests it at 0x14335EFE5). A
  // stream-out lets go of the object (+ 0x58 = 0, 0x1432F48D4) at once and the bit stays set till the world is gone.
  const BYTE HandleIsInBytes[] = { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8D, 0x59, 0x58, 0x0F, 0xB6,
    0xFA, 0x48, 0x89, 0xD9, 0xE8, 0xA7, 0xCB, 0xF8, 0xFF, 0xB9, 0x0F, 0xA2, 0x4E, 0xC3, 0x8D, 0x89 };   // 0x143363E60
  const BYTE HandleIndexBytes[] = { 0x48, 0x8B, 0x01, 0x48, 0x85, 0xC0, 0x75, 0x0C, 0xB8, 0x0F, 0xA2, 0x4E, 0xC3, 0x8D, 0x80, 0xF0,
    0x5D, 0xB2, 0x3C, 0xC3, 0x0F, 0xB7, 0x40, 0x0C, 0xC3 };   // 0x1432F0A20
  const BYTE HandleInBytes[] = { 0x48, 0x8B, 0x02, 0x48, 0x85, 0xC0, 0x74, 0x16, 0x8B, 0x48, 0x08, 0x83, 0xF9, 0x03, 0x74, 0x0B,
    0x83, 0xF9, 0x02, 0x75, 0x09, 0xF6, 0x40, 0x6C, 0x01, 0x75, 0x03, 0xB0, 0x01, 0xC3, 0x30, 0xC0,
    0xC3 };   // 0x1432F37E0
  const BYTE SubObjectVtableBytes[] = { 0x48, 0x8D, 0x05, 0xFA, 0x7C, 0x80, 0xFE, 0x48, 0x89, 0x03 };   // 0x14333B137
  const BYTE SubEntityVtableBytes[] = { 0x48, 0x8D, 0x05, 0x53, 0xAD, 0x7E, 0xFE, 0x48, 0x89, 0x07, 0x48, 0x8D, 0x05, 0x01, 0xAE, 0x7E,
    0xFE, 0x48, 0x89, 0x47, 0x48, 0x31, 0xF6, 0x48 };   // 0x14335CE66
  const BYTE SubAttachBitBytes[] = { 0x80, 0x8B, 0xD8, 0x00, 0x00, 0x00, 0x01 };   // 0x143364883
  const BYTE SubDetachBitBytes[] = { 0x53, 0x48, 0x83, 0xEC, 0x20, 0x80, 0xA1, 0xD8, 0x00, 0x00, 0x00, 0xFE };   // 0x143365B50

  const __int64 ManagerGlobalRva = 0x257C9D8, ManagerVTableRva = 0x1C64B90;
  const __int64 ManagerSlotRvas[3] = { 0x39DCBF0, 0x2A3AD20, 0x39D4500 };
  const __int64 SubEntityVTableRva = 0x1B47BC0, SubObjectVTableRva = 0x1B42E38;
  const __int64 SubListenerVTableRva = 0x1B47C78, SubAttachRva = 0x3364820, SubDetachRva = 0x3365B50;
  const unsigned GeneratedGroupHash = 1102366058u, ActiveMissionHash = 627307765u;
  const ULONGLONG ReadEveryMs = 1000, ChangeLogEveryMs = 5000, AfterLoadMs = 3000;

  // The flags the Pose window's guards read (each NameHash = djb2-xor of its name, in playerprogressiondata [read in data])
  struct StoryFlag
  {
    char const* Name;
    unsigned Hash;
  };
  const StoryFlag StoryFlags[story_reads::StoryFlagCount] = {
    { "CharacterState_Plastic", 3892623300u }, { "CharacterState_Icarus", 3236233931u },
    { "CharacterState_Rebecca", 1418020325u }, { "CharacterState_Nomad", 1913967133u },
    { "CharacterState_Birdman", 1057270219u }, { "CharacterState_Noah", 2400708316u },
    { "TrainstationStates_TrainstationRaidVersion", 1015417434u }, { "Generated_ActiveMission", 627307765u },
    { "Global_ForceRestartMission", 3734327703u }, { "Global_ReplayingMission", 3404585294u },
    { "Generated_AllMissionsDisabled", 2739492283u }, { "Global_MissionOOBRestrictionEnabled", 2114041742u },
    { "Music_MusicSegment", 1052910297u }, { "Drone Works_DroneWorksRV", 3402394878u },
    { "Drone Works_MissionStage", 3449576818u },
    // (2026-11-23, the story places' checks: Aline comes with Plastic's place only after Kingdom Debriefing; Birdman's
    // place makes him only after Birdman's Route or its scene, and not at his state 3 [read in data, the hubs reader and
    // the skeptic]. The other five are missions' completed flags (each mission's CompletedFlag is its GoldCompleted_*
    // flag [read in data, the skeptic's pp.py]), in the level log to be checked against the missions' own c1 there)
    { "GoldCompleted_Kingdom Debriefing", 1554920481u }, { "GoldCompleted_Birdman's Route", 1225801413u },
    { "Birdman's Route_SceneDone", 353198070u }, { "GoldCompleted_Kingdom", 964557594u },
    { "GoldCompleted_Reunion", 3363692723u }, { "GoldCompleted_Release", 3355076830u },
    { "GoldCompleted_Vive La Resistance Debriefing", 1508781966u }, { "GoldCompleted_Payback", 2531634740u } };

  bool g_ProgressionKnown = false, g_SubLevelsKnown = false;
  std::atomic<DWORD> g_ServerThread{ 0 };
  std::mutex g_CacheMutex;
  story_reads::Summary g_Cache{};          // under g_CacheMutex
  bool g_CacheOk = false;
  // (the server's thread's; the progression line: 23 flags, each up to its longest status, fit in 2000)
  ULONGLONG g_ReadAt = 0, g_ChangeLoggedAt = 0, g_LoadGoneAt = 0;
  bool g_LoggedThisLevel = false, g_Loading = false;
  char g_LastProgression[2000] = "", g_LastMissions[1400] = "";
  // The mission entities as last listed (the server's thread's: ReadMissions, StoryPlaceClear, MissionWorldClear), and
  // StoryPlaceClear's
  // listed names no mission entity had, each logged once a level (cleared at a loading screen)
  const int MissionsMost = 256;
  replay_assetlog::MissionNow g_MissionsSeen[MissionsMost];
  std::vector<std::string> g_UnfoundLogged;

  __int64 Base()
  {
    return (__int64)g_gameHandle;
  }

  bool Same(__int64 rva, BYTE const* bytes, size_t n)
  {
    __try
    {
      return !memcmp((BYTE const*)Base() + rva, bytes, n);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  __int64 QAt(__int64 address)
  {
    __try
    {
      return *(__int64 const*)address;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return 0;
    }
  }

  // The manager's own state for the log: its address, its load state, its count and buckets (false: not readable)
  bool ManagerState(__int64* mgr, int* loadState, unsigned* count, unsigned* buckets)
  {
    __try
    {
      *mgr = *(__int64 const*)(Base() + ManagerGlobalRva);
      if (*mgr < 0x10000 || *(__int64 const*)*mgr != Base() + ManagerVTableRva)
        return false;
      *loadState = *(int const*)(*mgr + 0x2B8);
      *count = *(unsigned const*)(*mgr + 0x2C);
      *buckets = *(unsigned const*)(*mgr + 0x28);
      return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // The walk (no C++ objects: __try). See StoryReads.h and the design, section 1.1
  int ReadFlagRaw(unsigned h, int* value)
  {
    __try
    {
      __int64 base = Base();
      __int64 mgr = *(__int64 const*)(base + ManagerGlobalRva);
      if (!mgr)
        return story_reads::Read_NoManager;
      if (mgr < 0x10000 || (mgr & 7) || *(__int64 const*)mgr != base + ManagerVTableRva)
        return story_reads::Read_Layout;
      // (its table's lock, CRITICAL_SECTION + 0x78: OwningThread + 0x88, RecursionCount + 0x84)
      if (*(__int64 const*)(mgr + 0x88) != 0 || *(int const*)(mgr + 0x84) != 0)
        return story_reads::Read_Busy;
      if (*(int const*)(mgr + 0x2B8) != 3)
        return story_reads::Read_NotLoaded;
      __int64 data = *(__int64 const*)(mgr + 8);
      if (data < 0x10000)
        return story_reads::Read_Layout;
      __int64 group = *(__int64 const*)(data + 0x28);
      if (group < 0x10000 || *(unsigned const*)(group + 0x18) != GeneratedGroupHash)
        return story_reads::Read_Layout;
      __int64 flags = *(__int64 const*)(group + 0x20);
      __int64 first = flags >= 0x10000 ? *(__int64 const*)flags : 0;
      if (first < 0x10000 || *(unsigned const*)(first + 0x10) != ActiveMissionHash)
        return story_reads::Read_Layout;
      unsigned n = *(unsigned const*)(mgr + 0x28);
      if (n < 2 || n > (1u << 20))
        return story_reads::Read_Layout;
      if (*(unsigned const*)(mgr + 0x2C) < 2000)
        return story_reads::Read_Few;
      __int64 buckets = *(__int64 const*)(mgr + 0x20);
      if (buckets < 0x10000 || *(unsigned __int64 const*)(buckets + (__int64)n * 8) != 0xFFFFFFFFFFFFFFFFull)
        return story_reads::Read_Layout;
      __int64 node = *(__int64 const*)(buckets + (__int64)(h % n) * 8);
      for (int steps = 0; node; ++steps)
      {
        if (steps >= 64 || node < 0x10000)
          return story_reads::Read_Fault;
        if (*(unsigned const*)node == h)
        {
          __int64 flag = *(__int64 const*)(node + 0x10);
          if (flag < 0x10000 || *(unsigned const*)(flag + 0x10) != h)
            return story_reads::Read_Layout;
          int v = *(int const*)(node + 0x18);
          if (*(__int64 const*)(mgr + 0x88) != 0)
            return story_reads::Read_Busy;
          *value = v;
          return story_reads::Read_Value;
        }
        node = *(__int64 const*)(node + 0x28);
      }
      return story_reads::Read_Absent;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return story_reads::Read_Fault;
    }
  }

  int SubLevelPhaseRaw(__int64 e, char* bundle, size_t size)
  {
    if (bundle && size)
      bundle[0] = 0;
    __try
    {
      __int64 base = Base();
      if (e < 0x10000 || *(__int64 const*)e != base + SubEntityVTableRva)
        return story_reads::Phase_Unknown;
      __int64 data = *(__int64 const*)(e + 0x28);
      char const* name = data >= 0x10000 ? *(char const* const*)(data + 0x90) : nullptr;
      if (bundle && size && (__int64)name >= 0x10000)
      {
        size_t i = 0;
        for (; i + 1 < size; ++i)
        {
          char c = name[i];
          if (!c)
            break;
          if (c < 0x20 || c > 0x7E)
          {
            i = 0;
            break;
          }
          bundle[i] = c;
        }
        bundle[i] = 0;
      }
      __int64 h = *(__int64 const*)(e + 0x58);
      if (!h || *(unsigned short const*)(h + 0xC) == 0xFFFF)
        return (*(BYTE const*)(e + 0x120) & 1) ? story_reads::Phase_Going : story_reads::Phase_Out;
      if (*(__int64 const*)h != base + SubObjectVTableRva)
        return story_reads::Phase_Unknown;
      unsigned state = *(unsigned const*)(h + 8);
      BYTE flags = *(BYTE const*)(h + 0x6C);
      // (in, as 0x1432F37E0 has it, before going)
      if (state == 3 || (state == 2 && !(flags & 1)))
        return story_reads::Phase_In;
      if (state >= 4 || (flags & 0x10))
        return story_reads::Phase_Going;
      return state == 0 ? story_reads::Phase_Asked : state == 1 ? story_reads::Phase_Bundle : story_reads::Phase_Making;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return story_reads::Phase_Unknown;
    }
  }

  // The missions now (server thread): the summary's mission part, and its log line
  void ReadMissions(story_reads::Summary& s, char* line, size_t size)
  {
    replay_assetlog::MissionNow const* missions = g_MissionsSeen;   // (the server's thread's)
    int n = replay_assetlog::MissionsNow(g_MissionsSeen, MissionsMost);
    // (the worlds: only with the sub-level code as known and the missions hooked; otherwise not read, not "none")
    bool hooked = replay_assetlog::MissionsHooked();
    bool worldsRead = g_SubLevelsKnown && hooked;
    s.Missions = n;
    s.Running = 0;
    s.Stepping = 0;
    s.WorldsIn = 0;
    s.RunningName[0] = s.WorldIn[0] = 0;
    char worlds[700] = "";
    size_t used = 0;
    for (int i = 0; i < n; ++i)
    {
      replay_assetlog::MissionNow const& m = missions[i];
      if (m.Running && !s.Running)
      {
        s.Running = 1;
        strncpy_s(s.RunningName, m.Name, _TRUNCATE);
      }
      s.Stepping += m.Step != 0;
      __int64 subs[2] = { m.SubLevel, m.PreSubLevel };
      for (int k = 0; k < 2 && worldsRead; ++k)
      {
        if (!subs[k])
          continue;
        char bundle[128];
        int phase = SubLevelPhaseRaw(subs[k], bundle, sizeof(bundle));
        if (phase == story_reads::Phase_Out)
          continue;
        if (!s.WorldsIn)
          _snprintf_s(s.WorldIn, sizeof(s.WorldIn), _TRUNCATE, "%s (its %s, %s)", m.Name, k ? "approach world" : "world",
            story_reads::PhaseText(phase));
        ++s.WorldsIn;
        if (used + 4 < sizeof(worlds))
        {
          _snprintf_s(worlds + used, sizeof(worlds) - used, _TRUNCATE, "%s'%s' %s %s", used ? ", " : "", m.Name,
            k ? "approach world" : "world", story_reads::PhaseText(phase));
          used = strlen(worlds);
        }
      }
    }
    // Generated_ActiveMission: the running mission's index, 0 none (0x143A76D96 sets + 0x11F when it equals the mission
    // asset's + 0x40)
    bool byEntity = s.Running == 1;
    int active = 0;
    int status = g_ProgressionKnown ? ReadFlagRaw(ActiveMissionHash, &active) : story_reads::Read_NotChecked;
    char activeText[160];
    if (status == story_reads::Read_Value || status == story_reads::Read_Absent)
    {
      char const* named = nullptr;
      for (int i = 0; i < n && active && !named; ++i)
        if (missions[i].Index == active)
          named = missions[i].Name;
      if (named)
        _snprintf_s(activeText, sizeof(activeText), _TRUNCATE, "Generated_ActiveMission %d, '%s'", active, named);
      else
        _snprintf_s(activeText, sizeof(activeText), _TRUNCATE, "Generated_ActiveMission %d%s", active, active ?
          ", no mission entity of that index seen" : "");
      if (!s.Running && active)
      {
        s.Running = 1;
        if (named)
          strncpy_s(s.RunningName, named, _TRUNCATE);
        else
          _snprintf_s(s.RunningName, sizeof(s.RunningName), _TRUNCATE, "mission index %d", active);
      }
    }
    else
    {
      _snprintf_s(activeText, sizeof(activeText), _TRUNCATE, "Generated_ActiveMission %s", story_reads::StatusText(status));
      if (!s.Running)
        s.Running = -1;
    }
    char running[300];
    if (s.Running == 1)
      _snprintf_s(running, sizeof(running), _TRUNCATE, "'%s' runs (%s; %s)", s.RunningName, byEntity ? "its + 0x11F" :
        "by the flag only", activeText);
    else if (s.Running == 0)
      _snprintf_s(running, sizeof(running), _TRUNCATE, "none running (%s)", activeText);
    else
      _snprintf_s(running, sizeof(running), _TRUNCATE, "whether one runs couldn't be read (%s)", activeText);
    _snprintf_s(line, size, _TRUNCATE, "Missions (read only): %d mission entities%s: %s; %d being started or stopped; worlds in: "
      "%s", n, hooked ? "" : " (the missions aren't hooked)", running, s.Stepping, !g_SubLevelsKnown ?
      "not read (the sub-level code isn't as the tools know it)" : !hooked ? "not read (the missions aren't hooked)" :
      s.WorldsIn ? worlds : "none");
    if (!worldsRead)
      s.WorldsIn = -1;
  }

  void ReadProgression(story_reads::Summary& s, char* line, size_t size)
  {
    s.Known = g_ProgressionKnown;
    __int64 mgr = 0;
    int loadState = -1;
    unsigned count = 0, buckets = 0;
    bool state = g_ProgressionKnown && ManagerState(&mgr, &loadState, &count, &buckets);
    s.LoadState = state ? loadState : -1;
    char values[1800] = "";
    size_t used = 0;
    int read = 0;
    for (int i = 0; i < story_reads::StoryFlagCount; ++i)
    {
      int v = 0;
      int status = g_ProgressionKnown ? ReadFlagRaw(StoryFlags[i].Hash, &v) : story_reads::Read_NotChecked;
      s.FlagStatus[i] = status;
      s.FlagValue[i] = status == story_reads::Read_Value ? v : 0;
      read += status == story_reads::Read_Value;
      if (used + 4 < sizeof(values))
      {
        if (status == story_reads::Read_Value)
          _snprintf_s(values + used, sizeof(values) - used, _TRUNCATE, "%s%s %d", used ? ", " : "", StoryFlags[i].Name, v);
        else
          _snprintf_s(values + used, sizeof(values) - used, _TRUNCATE, "%s%s %s", used ? ", " : "", StoryFlags[i].Name,
            story_reads::StatusText(status));
        used = strlen(values);
      }
    }
    s.Status = read ? story_reads::Read_Value : s.FlagStatus[0];
    if (!g_ProgressionKnown)
      _snprintf_s(line, size, _TRUNCATE, "Progression (read only): not read: the game's progression code isn't as the tools "
        "know it");
    else
      _snprintf_s(line, size, _TRUNCATE, "Progression (read only): manager 0x%I64X, load state %d, %u flags in %u buckets: %s "
        "(server thread %u)", mgr, loadState, count, buckets, values, GetCurrentThreadId());
  }

  // StoryPlaceClear's answer, its why written (why may be null)
  int Answer(int result, char* why, size_t size, char const* format, ...)
  {
    if (why && size)
    {
      va_list args;
      va_start(args, format);
      _vsnprintf_s(why, size, _TRUNCATE, format, args);
      va_end(args);
    }
    return result;
  }
}

void story_reads::Init()
{
  char const* bad = nullptr;
  __int64 base = Base();
  if (!Same(0x39DA880, LookupBytes, sizeof(LookupBytes)))
    bad = "0x1439DA880 (the flags' lookup)";
  else if (!Same(0x39DA170, FindBytes, sizeof(FindBytes)))
    bad = "0x1439DA170 (the lookup by hash)";
  else if (!Same(0x3A751B0, ReadValueBytes, sizeof(ReadValueBytes)) || !Same(0x3A751E6, ReadValueCallBytes,
           sizeof(ReadValueCallBytes)))
    bad = "0x143A751B0 (a flag's ReadValue)";
  else if (!Same(0x39D2B68, CtorVtableBytes, sizeof(CtorVtableBytes)) || !Same(0x39D2B98, CtorSettingsBytes,
           sizeof(CtorSettingsBytes)) || !Same(0x39D2D93, CtorPublishBytes, sizeof(CtorPublishBytes)))
    bad = "0x1439D2B40 (the manager's constructor)";
  else if (!Same(0x39D39CB, DtorClearBytes, sizeof(DtorClearBytes)))
    bad = "0x1439D39B0 (the manager's destructor)";
  else if (!Same(0x39DAD2C, ResetLockBytes, sizeof(ResetLockBytes)) || !Same(0x39E2F05, LoadStateBytes, sizeof(LoadStateBytes)))
    bad = "0x1439DAD00 / 0x1439E2F05 (its lock, its load state)";
  else if (!Same(0x30DE9B6, SentinelBytes, sizeof(SentinelBytes)))
    bad = "0x1430DE9B6 (its table's end)";
  else
    for (int i = 0; i < 3 && !bad; ++i)
      if (QAt(base + ManagerVTableRva + i * 8) != base + ManagerSlotRvas[i])
        bad = "the manager's vtable 0x141C64B90";
  g_ProgressionKnown = !bad;
  if (bad)
    util::log::Warning("Story reads: the game's progression code isn't as the tools know it (at %s): story states aren't read",
      bad);
  bad = nullptr;
  if (!Same(0x3363E60, HandleIsInBytes, sizeof(HandleIsInBytes)) || !Same(0x32F0A20, HandleIndexBytes, sizeof(HandleIndexBytes)) ||
      !Same(0x32F37E0, HandleInBytes, sizeof(HandleInBytes)))
    bad = "0x143363E60 / 0x1432F0A20 / 0x1432F37E0 (a sub-level's tests)";
  else if (!Same(0x333B137, SubObjectVtableBytes, sizeof(SubObjectVtableBytes)) || !Same(0x335CE66, SubEntityVtableBytes,
           sizeof(SubEntityVtableBytes)))
    bad = "0x14333B137 / 0x14335CE66 (the sub-level objects)";
  else if (!Same(0x3364883, SubAttachBitBytes, sizeof(SubAttachBitBytes)) || !Same(SubDetachRva, SubDetachBitBytes,
           sizeof(SubDetachBitBytes)) || QAt(base + SubListenerVTableRva + 2 * 8) != base + SubDetachRva ||
           QAt(base + SubListenerVTableRva + 6 * 8) != base + SubAttachRva)
    bad = "0x143364883 / 0x143365B50 / the listener vtable 0x141B47C78 (a world's attached bit)";
  g_SubLevelsKnown = !bad;
  if (bad)
    util::log::Warning("Story reads: the game's sub-level code isn't as the tools know it (at %s): mission worlds aren't read",
      bad);
  if (g_ProgressionKnown && g_SubLevelsKnown)
    util::log::Write("Story reads: the progression flags and the sub-levels' state as read (read only, on the server's update)");
}

bool story_reads::ProgressionKnown()
{
  return g_ProgressionKnown;
}

bool story_reads::SubLevelsKnown()
{
  return g_SubLevelsKnown;
}

int story_reads::ReadFlag(unsigned nameHash, int* value)
{
  int v = 0;
  if (value)
    *value = 0;
  if (!g_ProgressionKnown)
    return Read_NotChecked;
  if (GetCurrentThreadId() != g_ServerThread.load(std::memory_order_relaxed))
    return Read_WrongThread;
  int status = ReadFlagRaw(nameHash, &v);
  if (value && status == Read_Value)
    *value = v;
  return status;
}

int story_reads::SubLevelPhase(__int64 subEntity, char* bundle, size_t bundleSize)
{
  if (!g_SubLevelsKnown)
  {
    if (bundle && bundleSize)
      bundle[0] = 0;
    return Phase_Unknown;
  }
  return SubLevelPhaseRaw(subEntity, bundle, bundleSize);
}

char const* story_reads::StatusText(int status)
{
  switch (status)
  {
  case Read_Value:
    return "read";
  case Read_Absent:
    return "absent (0 to the game)";
  case Read_NoManager:
    return "no manager";
  case Read_Layout:
    return "not as the tools know it";
  case Read_Busy:
    return "busy (the game holds its lock)";
  case Read_NotLoaded:
    return "the save isn't applied (load state)";
  case Read_Few:
    return "too few flags (under 2000) to be the save's";
  case Read_Fault:
    return "unreadable";
  case Read_WrongThread:
    return "not on the server's thread";
  default:
    return "not checked";
  }
}

char const* story_reads::PhaseText(int phase)
{
  switch (phase)
  {
  case Phase_Out:
    return "out";
  case Phase_Asked:
    return "asked";
  case Phase_Bundle:
    return "its bundle loading";
  case Phase_Making:
    return "being made";
  case Phase_In:
    return "in";
  case Phase_Going:
    return "going";
  default:
    return "not readable";
  }
}

char const* story_reads::StoryFlagName(int index)
{
  return index >= 0 && index < StoryFlagCount ? StoryFlags[index].Name : "";
}

unsigned story_reads::StoryFlagHash(int index)
{
  return index >= 0 && index < StoryFlagCount ? StoryFlags[index].Hash : 0;
}

int story_reads::StoryFlagIndex(unsigned hash)
{
  for (int i = 0; i < StoryFlagCount; ++i)
    if (StoryFlags[i].Hash == hash)
      return i;
  return -1;
}

// See StoryReads.h. The order: what makes every other read moot first (-1 at once); then any mission running or being
// started or stopped (0); then Generated_ActiveMission and the listed missions' worlds, where a "not clear" answers before
// a "not readable" met earlier (a world read in is the answer, whatever else couldn't be read)
int story_reads::StoryPlaceClear(char const* const* missions, int count, char* why, size_t whySize)
{
  if (why && whySize)
    why[0] = 0;
  if (GetCurrentThreadId() != g_ServerThread.load(std::memory_order_relaxed))
    return Answer(-1, why, whySize, "not on the server's thread");
  if (!g_SubLevelsKnown)
    return Answer(-1, why, whySize, "the game's sub-level code isn't as the tools know it");
  if (!replay_assetlog::MissionsHooked())
    return Answer(-1, why, whySize, "the missions aren't hooked");
  int n = replay_assetlog::MissionsNow(g_MissionsSeen, MissionsMost);
  if (n <= 0)
    return Answer(-1, why, whySize, "no mission entities seen");
  // (a full list may have been cut: the missions past it aren't read)
  if (n >= MissionsMost)
    return Answer(-1, why, whySize, "%d mission entities or more: not all of them are read", MissionsMost);
  // Any mission, listed or not
  for (int i = 0; i < n; ++i)
    if (g_MissionsSeen[i].Running)
      return Answer(0, why, whySize, "'%s' runs now: story people aren't brought in while a mission runs",
        g_MissionsSeen[i].Name);
  for (int i = 0; i < n; ++i)
    if (g_MissionsSeen[i].Step != 0)
      return Answer(0, why, whySize, "'%s' is being started or stopped (its step %d): story people aren't brought in "
        "meanwhile", g_MissionsSeen[i].Name, g_MissionsSeen[i].Step);
  // Generated_ActiveMission (the running mission's index, 0 none): only a read value counts (busy, absent, or the code
  // not as known: not readable now)
  char unread[240] = "";
  int active = 0;
  int status = g_ProgressionKnown ? ReadFlagRaw(ActiveMissionHash, &active) : Read_NotChecked;
  if (status != Read_Value)
    _snprintf_s(unread, sizeof(unread), _TRUNCATE, "Generated_ActiveMission %s", StatusText(status));
  else if (active)
  {
    for (int i = 0; i < n; ++i)
      if (g_MissionsSeen[i].Index == active)
        return Answer(0, why, whySize, "'%s' runs now (by Generated_ActiveMission %d): story people aren't brought in "
          "while a mission runs", g_MissionsSeen[i].Name, active);
    return Answer(0, why, whySize, "mission index %d runs now (by Generated_ActiveMission; no mission entity of that "
      "index seen): story people aren't brought in while a mission runs", active);
  }
  // The listed missions' worlds and approach worlds, by SubLevelPhaseRaw (a link 0: none linked, as ReadMissions takes it)
  int listed = missions && count > 0 ? count : 0;
  for (int k = 0; k < listed; ++k)
  {
    char const* name = missions[k] ? missions[k] : "";
    bool found = false;
    for (int i = 0; i < n; ++i)
    {
      replay_assetlog::MissionNow const& m = g_MissionsSeen[i];
      if (!name[0] || _stricmp(m.Name, name))
        continue;
      found = true;
      __int64 subs[2] = { m.SubLevel, m.PreSubLevel };
      for (int w = 0; w < 2; ++w)
      {
        if (!subs[w])
          continue;
        int phase = SubLevelPhaseRaw(subs[w], nullptr, 0);
        if (phase == Phase_Unknown)
        {
          if (!unread[0])
            _snprintf_s(unread, sizeof(unread), _TRUNCATE, "'%s''s %s isn't readable", m.Name, w ? "approach world" :
              "world");
        }
        else if (phase != Phase_Out)
          return Answer(0, why, whySize, "'%s''s %s isn't out now (%s): that mission is linked to this place", m.Name,
            w ? "approach world" : "world", PhaseText(phase));
      }
    }
    if (found)
      continue;
    if (!unread[0])
      _snprintf_s(unread, sizeof(unread), _TRUNCATE, "no mission entity named '%s' seen (of %d)", name, n);
    bool logged = false;
    for (std::string const& seen : g_UnfoundLogged)
      logged = logged || !_stricmp(seen.c_str(), name);
    if (!logged)
    {
      g_UnfoundLogged.push_back(name);
      util::log::Warning("Story reads: no mission entity named '%s' seen (of %d mission entities): whether its worlds are "
        "in isn't read, so the story places linked to it read as not readable now", name, n);
    }
  }
  if (unread[0])
    return Answer(-1, why, whySize, "%s", unread);
  return Answer(1, why, whySize, "no mission runs or is being started or stopped, and every world of its %d linked "
    "missions reads out", listed);
}

// See StoryReads.h. StoryPlaceClear's reads of a listed mission, for that mission alone: what makes every other read
// moot first (-1 at once); then its entities (one, as a rule) running or being started or stopped (0); then
// Generated_ActiveMission and its worlds, where a "not clear" answers before a "not readable" met earlier
int story_reads::MissionWorldClear(char const* mission, char* why, size_t whySize)
{
  if (why && whySize)
    why[0] = 0;
  if (GetCurrentThreadId() != g_ServerThread.load(std::memory_order_relaxed))
    return Answer(-1, why, whySize, "not on the server's thread");
  if (!g_SubLevelsKnown)
    return Answer(-1, why, whySize, "the game's sub-level code isn't as the tools know it");
  if (!replay_assetlog::MissionsHooked())
    return Answer(-1, why, whySize, "the missions aren't hooked");
  char const* name = mission ? mission : "";
  int n = replay_assetlog::MissionsNow(g_MissionsSeen, MissionsMost);
  if (n <= 0)
    return Answer(-1, why, whySize, "no mission entities seen");
  // (a full list may have been cut: the missions past it aren't read)
  if (n >= MissionsMost)
    return Answer(-1, why, whySize, "%d mission entities or more: not all of them are read", MissionsMost);
  int found = 0;
  char const* foundName = name;
  for (int i = 0; i < n; ++i)
  {
    replay_assetlog::MissionNow const& m = g_MissionsSeen[i];
    if (!name[0] || _stricmp(m.Name, name))
      continue;
    if (!found++)
      foundName = m.Name;
    if (m.Running)
      return Answer(0, why, whySize, "'%s' runs now (its + 0x11F)", m.Name);
    if (m.Step != 0)
      return Answer(0, why, whySize, "'%s' is being started or stopped (its step %d)", m.Name, m.Step);
  }
  if (!found)
    return Answer(-1, why, whySize, "no mission entity named '%s' seen (of %d)", name, n);
  // Generated_ActiveMission (the running mission's index, 0 none): only a read value counts (busy, absent, or the code
  // not as known: not readable now)
  char unread[240] = "";
  int active = 0;
  int status = g_ProgressionKnown ? ReadFlagRaw(ActiveMissionHash, &active) : Read_NotChecked;
  if (status != Read_Value)
    _snprintf_s(unread, sizeof(unread), _TRUNCATE, "Generated_ActiveMission %s", StatusText(status));
  else if (active)
    for (int i = 0; i < n; ++i)
      if (g_MissionsSeen[i].Index == active && !_stricmp(g_MissionsSeen[i].Name, name))
        return Answer(0, why, whySize, "'%s' runs now (by Generated_ActiveMission %d)", g_MissionsSeen[i].Name, active);
  // Its world and approach world, by SubLevelPhaseRaw (a link 0: none linked, as ReadMissions takes it)
  bool worldOut = false, approachOut = false;
  for (int i = 0; i < n; ++i)
  {
    replay_assetlog::MissionNow const& m = g_MissionsSeen[i];
    if (_stricmp(m.Name, name))
      continue;
    __int64 subs[2] = { m.SubLevel, m.PreSubLevel };
    for (int w = 0; w < 2; ++w)
    {
      if (!subs[w])
        continue;
      int phase = SubLevelPhaseRaw(subs[w], nullptr, 0);
      if (phase == Phase_Unknown)
      {
        if (!unread[0])
          _snprintf_s(unread, sizeof(unread), _TRUNCATE, "'%s''s %s isn't readable", m.Name, w ? "approach world" : "world");
      }
      else if (phase != Phase_Out)
        return Answer(0, why, whySize, "'%s''s %s isn't out now (%s)", m.Name, w ? "approach world" : "world",
          PhaseText(phase));
      else if (w)
        approachOut = true;
      else
        worldOut = true;
    }
  }
  if (unread[0])
    return Answer(-1, why, whySize, "%s", unread);
  char entities[48] = "";
  if (found > 1)
    _snprintf_s(entities, sizeof(entities), _TRUNCATE, " (%d mission entities of that name)", found);
  return Answer(1, why, whySize, "'%s' doesn't run and isn't being started or stopped (Generated_ActiveMission %d), and %s%s",
    foundName, active, worldOut && approachOut ? "its world and approach world read out" : worldOut ? "its world reads out" :
    approachOut ? "its approach world reads out" : "no world of it is linked", entities);
}

void story_reads::ServerUpdate(bool watched)
{
  g_ServerThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
  if (g_shutdown || (!g_ProgressionKnown && !g_SubLevelsKnown))
    return;
  ULONGLONG now = GetTickCount64();
  // A loading screen: nothing read meanwhile, logged again after it (once a level)
  if (util::hooks::LoadScreenShown())
  {
    g_Loading = true;
    g_LoggedThisLevel = false;
    g_UnfoundLogged.clear();
    return;
  }
  if (g_Loading)
  {
    g_Loading = false;
    g_LoadGoneAt = now;
  }
  bool diagnostics = util::DiagnosticsOn();
  if (!watched && !diagnostics)
    return;
  if (now - g_ReadAt < ReadEveryMs || (g_LoadGoneAt && now - g_LoadGoneAt < AfterLoadMs))
    return;
  g_ReadAt = now;
  Summary s{};
  {
    std::lock_guard<std::mutex> lock(g_CacheMutex);
    s = g_Cache;
  }
  char progression[2000], missions[1400];
  ReadProgression(s, progression, sizeof(progression));
  ReadMissions(s, missions, sizeof(missions));
  s.At = now;
  {
    std::lock_guard<std::mutex> lock(g_CacheMutex);
    g_Cache = s;
    g_CacheOk = true;
  }
  // Logged once a level while the Spawn list watches; with Diagnostics on, again when a line changes (every
  // ChangeLogEveryMs at most: a change meanwhile is logged after it)
  bool progressionChanged = strcmp(progression, g_LastProgression) != 0;
  bool missionsChanged = strcmp(missions, g_LastMissions) != 0;
  bool first = watched && !g_LoggedThisLevel;
  if (!first && !(diagnostics && (progressionChanged || missionsChanged) && now - g_ChangeLoggedAt >= ChangeLogEveryMs))
    return;
  if (first || progressionChanged)
    util::log::Write("%s", progression);
  if (first || missionsChanged)
    util::log::Write("%s", missions);
  g_LoggedThisLevel = g_LoggedThisLevel || first;
  g_ChangeLoggedAt = now;
  strcpy_s(g_LastProgression, progression);
  strcpy_s(g_LastMissions, missions);
}

bool story_reads::Cached(Summary& out)
{
  std::lock_guard<std::mutex> lock(g_CacheMutex);
  out = g_Cache;
  return g_CacheOk;
}
