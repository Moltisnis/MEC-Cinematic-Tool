#include "Util.h"
#include "PackedResource.h"
#include "../Main.h"

#include <atomic>
#include <codecvt>
#include <locale>
#include <mutex>

bool util::g_DiagnosticsOn = false;

bool util::IsMecmpLoaded()
{
  static std::atomic<ULONGLONG> s_checkedAt{ 0 };
  static std::atomic<bool> s_loaded{ false };
  ULONGLONG now = GetTickCount64();
  if (now - s_checkedAt >= 1000)
  {
    s_checkedAt = now;
    bool loaded = GetModuleHandleW(L"mecmp.dll") != nullptr;
    if (loaded != s_loaded.exchange(loaded))
      util::log::Write(loaded ? "MECMP is open: the time of day controls are disabled, MECMP syncs the time of day"
        : "MECMP is closed: the time of day controls are back");
  }
  return s_loaded;
}

// The server's time of day clock (2026-11-22, offline: the game image of 2026-11-15; Research_GridNode_2026-11-22.md
// A5 / B12). TimeOfDayClockEntity's constructor (0x143BC3BE0) makes its realm's TimeOfDayClockUpdater the first time
// ([entity + 0x18] & 1; 0x30 bytes, vtable 0x141CD82A0, + 0x20 its realm) and keeps it at 0x142598AC0 + realm * 8,
// so there's one a realm. An enabled clock puts itself at the updater's + 0x28 when that's empty (0x143BC4BDC), a
// disabled one clears it when it's itself (0x143BC4B9B), the updater's release clears its slot and deletes it
// (0x143BC4C00; its base destructor 0x143170FA0 unlinks it and sets vtable 0x141AF59F0), its update runs that clock
// (0x143BC6410). Realm 1 is the server's ("..._Server" / "PamServer..." updaters are made with 1, "..._Client" with
// 0). The old way, [[[0x14255C2F8] + 8] + 0x28] (MEC-TC's), starts at the static NetworkedMessageUpdater
// (0x14255C2F0, realm 1): + 8 is the link to the next server updater made after it, so it reaches the clock's updater
// only while that's the second after it. Either way is taken only through a live server TimeOfDayClockUpdater (its
// vtable, realm 1) to a ServerTimeOfDayClockEntity (vtable 0x141CD8438 -> TypeInfo 0x142896A70; nothing derives from
// it; a destroyed one has the entity base's vtable 0x141AF2670), the old way only when the holder gives none. Both
// end at the one updater's + 0x28, so they give the same clock whenever the old way reaches it. The clock's
// destructor doesn't clear + 0x28 (only its disable does): a clock destroyed without it fails the vtable check once
// the entity base's destructor has run (until its memory is used again).
namespace
{
  const __int64 ClockUpdaterVTableRva = 0x1CD82A0;   // TimeOfDayClockUpdater (written by 0x143BC3C76 and its destructor)
  const __int64 ServerClockVTableRva = 0x1CD8438;    // ServerTimeOfDayClockEntity (as VisualsManager's ReadClockHold)
  const int ServerRealm = 1;
  const int UpdaterRealmOffset = 0x20;
  const int UpdaterClockOffset = 0x28;
  const int ClockTimeOffset = 0x30;
  const ULONGLONG ClockCompareMs = 1000;   // the old way read against the holder at most this often
  const int ClockLinesMost = 16;           // "the server clock is" lines a game, at most
  const int RelationLinesMost = 8;         // "the old path now" lines a game, at most

  std::mutex g_ClockInitMutex;
  std::atomic<bool> g_ClockReady{ false };
  std::atomic<__int64> g_ClockUpdaters{ 0 };     // OFFSET_TODCLOCKUPDATERS (0: none, or not looked up yet)
  std::atomic<__int64> g_ClockOldPath{ 0 };      // OFFSET_TIMEOFDAY (0: none, or not looked up yet)
  std::atomic<__int64> g_ClockLogged{ 0 };       // the clock seen last (0: none since), for its line
  std::atomic<int> g_ClockLines{ 0 };
  std::atomic<ULONGLONG> g_ClockComparedAt{ 0 };
  std::atomic<int> g_OldRelation{ -1 };          // the old way against the holder: 0 none, 1 the same, 2 another
  std::atomic<int> g_RelationLines{ 0 };
  std::atomic<bool> g_ClocksDifferLogged{ false };

  bool ClockPointerPlausible(__int64 p) { return p > 0x10000 && p < 0x7FFFFFFFFFFF && (p & 7) == 0; }

  // The clock a live server TimeOfDayClockUpdater holds (+ 0x28) when it's a server clock, else 0 (a fault goes to
  // the caller's __try)
  __int64 ServerClockOf(__int64 updater)
  {
    if (!ClockPointerPlausible(updater))
      return 0;
    __int64 base = (__int64)g_gameHandle;
    if (*(__int64 const*)updater != base + ClockUpdaterVTableRva ||
        *(int const*)(updater + UpdaterRealmOffset) != ServerRealm)
      return 0;
    __int64 clock = *(__int64 const*)(updater + UpdaterClockOffset);
    if (!ClockPointerPlausible(clock))
      return 0;
    return *(__int64 const*)clock == base + ServerClockVTableRva ? clock : 0;
  }

  __int64 HolderServerClock()      // [[0x142598AC8] + 0x28]
  {
    __int64 updaters = g_ClockUpdaters.load(std::memory_order_relaxed);
    if (!updaters)
      return 0;
    __try { return ServerClockOf(*(__int64 const*)(updaters + ServerRealm * 8)); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
  }

  __int64 OldPathServerClock()     // [[[0x14255C2F8] + 8] + 0x28]
  {
    __int64 oldPath = g_ClockOldPath.load(std::memory_order_relaxed);
    if (!oldPath)
      return 0;
    __try
    {
      __int64 p = *(__int64 const*)oldPath;
      return ClockPointerPlausible(p) ? ServerClockOf(*(__int64 const*)(p + 8)) : 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
  }

  float ClockTime(__int64 clock)
  {
    __try { return *(volatile float const*)(clock + ClockTimeOffset); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1.f; }
  }
}

void util::InitServerTimeOfDayClock()
{
  // Looked up again while still 0, so a call before offsets::Scan doesn't leave every module without the clock
  std::lock_guard<std::mutex> lock(g_ClockInitMutex);
  if (!g_ClockUpdaters.load(std::memory_order_relaxed))
    g_ClockUpdaters.store(util::offsets::GetOffset("OFFSET_TODCLOCKUPDATERS"), std::memory_order_relaxed);
  if (!g_ClockOldPath.load(std::memory_order_relaxed))
    g_ClockOldPath.store(util::offsets::GetOffset("OFFSET_TIMEOFDAY"), std::memory_order_relaxed);
  g_ClockReady.store(true, std::memory_order_release);
}

bool util::ServerTimeOfDayClockKnown()
{
  return g_ClockReady.load(std::memory_order_acquire) &&
    (g_ClockUpdaters.load(std::memory_order_relaxed) || g_ClockOldPath.load(std::memory_order_relaxed));
}

__int64 util::ServerTimeOfDayClock()
{
  if (!g_ClockReady.load(std::memory_order_acquire))
    return 0;
  __int64 holder = HolderServerClock();
  __int64 clock = holder ? holder : OldPathServerClock();
  if (!clock)
  {
    g_ClockLogged.store(0, std::memory_order_relaxed);   // the next clock is logged, even at the same address
    return 0;
  }
  bool firstSight = false, oldRead = false;
  __int64 old = 0;
  // A clock not seen since the last none (a level loaded): which way gave it, and what the other way gives (the
  // holder's line is a diagnostic one, the old way's alone a warning)
  if (g_ClockLogged.load(std::memory_order_relaxed) != clock && g_ClockLogged.exchange(clock) != clock)
  {
    firstSight = true;
    if (holder)
    {
      old = OldPathServerClock();
      oldRead = true;
    }
    if ((!holder || util::DiagnosticsOn()) && g_ClockLines.fetch_add(1) < ClockLinesMost)
    {
      if (holder)
        util::log::Write("Time of day (diagnostic): the server clock is 0x%I64X (the game's holder [0x%I64X] + 0x28; "
          "the old path %s)", clock, g_ClockUpdaters.load(std::memory_order_relaxed) + ServerRealm * 8,
          old == holder ? "gives the same" : old ? "gives another one" : "gives none");
      else
        util::log::Warning("Time of day: the server clock is 0x%I64X, found by the old path only ([[[0x%I64X] + 8] + "
          "0x28]; the game's holder gives none)", clock, g_ClockOldPath.load(std::memory_order_relaxed));
    }
  }
  // While the holder gives one, the old way is read against it once a second (by whichever thread comes first): a
  // change logged (a diagnostic line; a clock's first sight says it in its own), two clocks once a game
  if (holder)
  {
    if (!oldRead)
    {
      ULONGLONG now = GetTickCount64(), at = g_ClockComparedAt.load(std::memory_order_relaxed);
      if (now - at >= ClockCompareMs && g_ClockComparedAt.compare_exchange_strong(at, now))
      {
        old = OldPathServerClock();
        oldRead = true;
      }
    }
    if (oldRead)
    {
      int relation = !old ? 0 : old == holder ? 1 : 2;
      if (g_OldRelation.exchange(relation) != relation && !firstSight && util::DiagnosticsOn() &&
          g_RelationLines.fetch_add(1) < RelationLinesMost)
        util::log::Write("Time of day (diagnostic): the old path [[[OFFSET_TIMEOFDAY] + 8] + 0x28] now %s",
          relation == 1 ? "gives the same server clock" : relation == 2 ? "gives another server clock" : "gives none");
      if (relation == 2 && !g_ClocksDifferLogged.exchange(true))
        util::log::Warning("Time of day: the game's holder and the old path give two server clocks (0x%I64X and "
          "0x%I64X): the holder's is used (logged once)", holder, old);
    }
  }
  return clock;
}

float util::ServerTimeOfDaySeconds()
{
  __int64 clock = ServerTimeOfDayClock();
  if (!clock)
    return -1.f;
  float seconds = ClockTime(clock);
  return seconds >= 0.f && seconds <= 86400.f ? seconds : -1.f;
}

bool util::GetPackedResource(int ID, UnpackedResource& out)
{
  void* data = nullptr;
  DWORD size = 0;
  if (!GetResource(ID, data, size))
    return false;
  char whyNot[200] = "";
  if (UnpackResource((BYTE const*)data, size, out, whyNot, sizeof(whyNot)))
    return true;
  util::log::Error("Resource %d couldn't be unpacked: %s", ID, whyNot);
  return false;
}

// Loads resource data from the .dll file based on resource IDs in resource.h
bool util::GetResource(int ID, void* &pData, DWORD& size)
{
  HRSRC rc = FindResource(g_dllHandle, MAKEINTRESOURCE(ID), RT_RCDATA);
  if (!rc)
  {
    util::log::Error("FindResource failed, GetLastError 0x%X resource ID %d", GetLastError(), ID);
    return false;
  }

  HGLOBAL hglobal = LoadResource(g_dllHandle, rc);
  if (!hglobal)
  {
    util::log::Error("LoadResource failed, GetLastError 0x%X resource ID %d", GetLastError(), ID);
    return false;
  }

  pData = LockResource(hglobal);
  size = SizeofResource(g_dllHandle, rc);

  if (pData == nullptr || size == 0)
  {
    util::log::Error("GetResource returned empty data, GetLastError 0x%X resource ID %d", GetLastError(), ID);
    return false;
  }

  return true;
}

double util::math::CatmullRomInterpolate(double y0, double y1, double y2, double y3, double mu)
{
  double mu2 = mu * mu;
  double a0 = -0.5 * y0 + 1.5 * y1 - 1.5 * y2 + 0.5 * y3;
  double a1 = y0 - 2.5 * y1 + 2 * y2 - 0.5 * y3;
  double a2 = -0.5 * y0 + 0.5 * y2;
  double a3 = y1;

  return a0 * mu * mu2 + a1 * mu2 + a2 * mu + a3;
}

std::string util::VkToString(DWORD vk)
{
  unsigned int scanCode = MapVirtualKey(vk, MAPVK_VK_TO_VSC);

  switch (vk)
  {
    case VK_LEFT: case VK_UP: case VK_RIGHT: case VK_DOWN: // arrow keys
    case VK_PRIOR: case VK_NEXT: // page up and page down
    case VK_END: case VK_HOME:
    case VK_INSERT: case VK_DELETE:
    case VK_DIVIDE: // numpad slash
    case VK_NUMLOCK:
    {
      scanCode |= 0x100; // set extended bit
      break;
    }
  }

  wchar_t wKeyName[50];
  memset(wKeyName, 0, 100);

  int length = GetKeyNameTextW(scanCode << 16, (LPWSTR)&wKeyName, 50);
  wKeyName[length] = L'\0';

  std::wstring_convert<std::codecvt_utf8<wchar_t>> utf8_conv;
  return utf8_conv.to_bytes(wKeyName);
}

std::string util::KeyLparamToString(LPARAM lparam)
{
  unsigned int scanCode = (lparam >> 16) & 0xFF;
  if ((lparam >> 24) & 1)
    scanCode |= 0x100;

  wchar_t wKeyName[50];
  memset(wKeyName, 0, 100);

  int length = GetKeyNameTextW(scanCode << 16, (LPWSTR)&wKeyName, 50);
  wKeyName[length] = L'\0';

  std::wstring_convert<std::codecvt_utf8<wchar_t>> utf8_conv;
  return utf8_conv.to_bytes(wKeyName);
}

BYTE util::CharToByte(char c)
{
  // Converts a single hex digit. (sscanf on &c read past the
  // character since it isn't null terminated.)
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return 0;
}
