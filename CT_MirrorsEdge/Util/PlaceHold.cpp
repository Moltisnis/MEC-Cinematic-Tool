#include "PlaceHold.h"
#include "Util.h"
#include "../Main.h"
#include "../Camera/PoseLone.h"
#include "../Camera/PoseSpawn.h"
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <intrin.h>
#include <mutex>
#include <new>

// See PlaceHold.h. The game's code, read in GameImage_2026-11-15 (Spawn_All_2026-11-22\snapback_design / _skeptic):
// - PamServerCharacterEntity (vtable 0x141C3FCB0) slot 2 holds 0x143925DD0, a jmp to the server characters' property
//   handler 0x143376E30; PamClientCharacterEntity (0x141C3C760) slot 2 holds 0x143919960 (it calls the client base handler
//   0x1432275E0 first). Each value is in the image once; nothing calls them directly: every property write to these classes
//   goes through the slot. The handlers start with cmp dword [rdx], 0x7C46EA68 (ControllableTransform); the value's 4 rows
//   are at [rdx + 8]. Their shared tail 0x14318D640 does nothing for that id, so skipping the call for it is "that write never
//   happened" (the update clears any override every frame). Every caller ignores rax.
// - The slots are read-only data: written with VirtualProtect and a compare-exchange that only replaces the game's own value
//   (and only puts it back over the tools' own), only while something is held.
namespace
{
  const __int64 ServerSlotRva = 0x1C3FCC0, ClientSlotRva = 0x1C3C770;
  const __int64 ServerOriginalRva = 0x3925DD0, ClientOriginalRva = 0x3919960;
  const __int64 ServerHandlerRva = 0x3376E30, ServerTailJmpRva = 0x33770CC;
  const __int64 ClientCtCmpRva = 0x39199D2, ClientBaseRva = 0x32275E0, ClientBaseTailJmpRva = 0x3227891;
  const __int64 PropertyTailRva = 0x318D640;
  const __int64 ClientCharacterVTableRva = 0x1C3C760;
  const __int64 TeleportSetTransformReturnRva = 0x33788BB;   // (the teleport's call of the models' setTransform)
  const unsigned ControllableTransform = 0x7C46EA68u;
  const BYTE ServerThunkBytes[] = { 0xE9, 0x5B, 0x10, 0xA5, 0xFF };
  const BYTE ServerHandlerBytes[] = { 0x49, 0x89, 0xE3, 0x49, 0x89, 0x5B, 0x08, 0x49, 0x89, 0x7B, 0x18, 0x55, 0x49, 0x8D, 0x6B,
    0x98, 0x48, 0x81, 0xEC, 0x60, 0x01, 0x00, 0x00, 0x81, 0x3A, 0x68, 0xEA, 0x46, 0x7C, 0x48, 0x89, 0xD7, 0x48, 0x89, 0xCB, 0x0F,
    0x85, 0x59, 0x02, 0x00, 0x00 };
  const BYTE ServerTailJmpBytes[] = { 0xE9, 0x6F, 0x65, 0xE1, 0xFF };
  const BYTE ClientHandlerBytes[] = { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00, 0x48, 0x89,
    0xD3, 0x48, 0x89, 0xCF, 0xE8, 0x68, 0xDC, 0x90, 0xFF };
  const BYTE ClientCtCmpBytes[] = { 0x3D, 0x68, 0xEA, 0x46, 0x7C };
  const BYTE ClientBaseBytes[] = { 0x49, 0x89, 0xE3, 0x49, 0x89, 0x5B, 0x18, 0x49, 0x89, 0x73, 0x20, 0x55, 0x49, 0x8D, 0x6B,
    0x98, 0x48, 0x81, 0xEC, 0x60, 0x01, 0x00, 0x00, 0x81, 0x3A, 0x68, 0xEA, 0x46, 0x7C };
  const BYTE ClientBaseTailJmpBytes[] = { 0xE9, 0xAA, 0x5D, 0xF6, 0xFF };
  const BYTE PropertyTailBytes[] = { 0x81, 0x3A, 0x00, 0xA0, 0x28, 0x00, 0x0F, 0x85, 0xE4, 0x86, 0x15, 0x00, 0xC3 };
  const int ChunkEntries = 64;

  struct Entry
  {
    std::atomic<__int64> Server{ 0 }, Client{ 0 };
    std::atomic<unsigned> ServerDrops{ 0 }, ClientDrops{ 0 }, ServerFrom{ 0 }, ClientFrom{ 0 };
    std::atomic<unsigned> SetTransforms{ 0 }, TeleportSetTransforms{ 0 }, SetTransformFrom{ 0 };
    std::atomic<int> ServerFirst{ 0 }, ClientFirst{ 0 };   // the first drop's capture: 0 none, 1 being written, 2 written
    float ServerAsked[3] = {}, ClientAsked[3] = {};     // (written once by the first drop, read after its flag is 2)
    bool ServerAskedRead = false, ClientAskedRead = false;
    bool ServerAskedWorld = false, ClientAskedWorld = false;
    std::atomic<DWORD> ServerThread{ 0 }, ClientThread{ 0 };
    ULONGLONG HeldAt = 0;                                // (under g_Mutex)
    unsigned PassedAt = 0;                               // (under g_Mutex) g_Passed when it was held
  };
  // All of them, a chunk at a time: one is added under g_Mutex once every entry is held, its Next set once, and never freed
  // (the detours and NoteSetTransform walk them with no lock, at the tools' shutdown too)
  struct Chunk
  {
    Entry Entries[ChunkEntries];
    std::atomic<Chunk*> Next{ nullptr };
  };
  Chunk g_FirstChunk;
  struct EntryWalk
  {
    struct At
    {
      Chunk* In;
      int Index;
      bool operator!=(At const& other) const { return In != other.In; }
      Entry& operator*() const { return In->Entries[Index]; }
      void operator++()
      {
        if (++Index < ChunkEntries)
          return;
        In = In->Next.load(std::memory_order_acquire);
        Index = 0;
      }
    };
    At begin() const { return { &g_FirstChunk, 0 }; }
    At end() const { return { nullptr, 0 }; }
  } const g_Entries;
  std::atomic<int> g_Held{ 0 };
  std::atomic<unsigned> g_Passed{ 0 };
  std::mutex g_Mutex;                  // Hold, SetClient, Release, Forget, Read, the slots' patching
  bool g_Available = false, g_Patched = false;
  std::atomic<bool> g_Mecmp{ false };  // (set under g_Mutex, never cleared; read by the menu too)
  char g_Why[200] = "not checked yet";
  typedef __int64(__fastcall* tProperty)(__int64, unsigned const*, __int64, __int64);

  __int64 Base()
  {
    return (__int64)g_gameHandle;
  }

  unsigned RvaOf(void* address)
  {
    __int64 rva = (__int64)address - Base();
    return rva > 0 && rva < 0x10000000 ? (unsigned)rva : 0;
  }

  // The translation row the write asks for (its value's 4 rows at [p + 8]), and whether it's in the world (row 3's w the
  // engine's world mark, as the handlers test it) or in its parent's space
  bool AskedRow(unsigned const* p, float* out, bool* world)
  {
    __try
    {
      float const* rows = *(float const* const*)((char const*)p + 8);
      if ((__int64)rows < 0x10000)
        return false;
      out[0] = rows[12];
      out[1] = rows[13];
      out[2] = rows[14];
      *world = ((unsigned const*)rows)[15] == 0xAFAFAFAFu;
      return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  // The detours' check (lock-free): a held one's write counted and skipped
  bool Drop(__int64 e, int side, unsigned const* p, void* from)
  {
    for (Entry& x : g_Entries)
    {
      __int64 server = x.Server.load(std::memory_order_acquire);
      if (!server || (side == 0 ? server != e : x.Client.load(std::memory_order_acquire) != e))
        continue;
      std::atomic<unsigned>& drops = side == 0 ? x.ServerDrops : x.ClientDrops;
      drops.fetch_add(1, std::memory_order_relaxed);
      std::atomic<int>& first = side == 0 ? x.ServerFirst : x.ClientFirst;
      int expected = 0;
      if (first.load(std::memory_order_relaxed) == 0 && first.compare_exchange_strong(expected, 1))
      {
        (side == 0 ? x.ServerFrom : x.ClientFrom).store(RvaOf(from), std::memory_order_relaxed);
        float* asked = side == 0 ? x.ServerAsked : x.ClientAsked;
        (side == 0 ? x.ServerAskedRead : x.ClientAskedRead) = AskedRow(p, asked, side == 0 ? &x.ServerAskedWorld :
          &x.ClientAskedWorld);
        (side == 0 ? x.ServerThread : x.ClientThread).store(GetCurrentThreadId(), std::memory_order_relaxed);
        first.store(2, std::memory_order_release);
      }
      return true;
    }
    return false;
  }

  __int64 __fastcall hServerProperty(__int64 e, unsigned const* p, __int64 r8, __int64 r9)
  {
    if (g_Held.load(std::memory_order_acquire) > 0 && p && *p == ControllableTransform)
    {
      if (Drop(e, 0, p, _ReturnAddress()))
        return 0;
      g_Passed.fetch_add(1, std::memory_order_relaxed);
    }
    return ((tProperty)(Base() + ServerOriginalRva))(e, p, r8, r9);
  }

  __int64 __fastcall hClientProperty(__int64 e, unsigned const* p, __int64 r8, __int64 r9)
  {
    if (g_Held.load(std::memory_order_acquire) > 0 && p && *p == ControllableTransform)
    {
      if (Drop(e, 1, p, _ReturnAddress()))
        return 0;
      g_Passed.fetch_add(1, std::memory_order_relaxed);
    }
    return ((tProperty)(Base() + ClientOriginalRva))(e, p, r8, r9);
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

  __int64 ReadQword(__int64 address)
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

  // A jmp / call rel32 at rva goes to target
  bool GoesTo(__int64 rva, __int64 targetRva)
  {
    __try
    {
      BYTE const* p = (BYTE const*)Base() + rva;
      return (p[0] == 0xE9 || p[0] == 0xE8) && rva + 5 + *(int const*)(p + 1) == targetRva;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
      return false;
    }
  }

  bool IsClientCharacter(__int64 client)
  {
    return client >= 0x10000 && ReadQword(client) == Base() + ClientCharacterVTableRva;
  }

  // Only the game's own value replaced, only the tools' own put back
  bool PatchSlot(__int64 slotRva, __int64 from, __int64 to)
  {
    __int64* slot = (__int64*)(Base() + slotRva);
    DWORD old = 0, tmp = 0;
    if (!VirtualProtect(slot, sizeof(__int64), PAGE_READWRITE, &old))
      return false;
    __int64 seen = InterlockedCompareExchange64(slot, to, from);
    VirtualProtect(slot, sizeof(__int64), old, &tmp);
    return seen == from;
  }

  // Under g_Mutex
  bool PatchOn(char* why, size_t whySize)
  {
    if (g_Patched)
      return true;
    __int64 serverOriginal = Base() + ServerOriginalRva, clientOriginal = Base() + ClientOriginalRva;
    if (!PatchSlot(ServerSlotRva, serverOriginal, (__int64)&hServerProperty))
    {
      _snprintf_s(why, whySize, _TRUNCATE, "the server characters' property slot (0x%llX) isn't the game's any more (another "
        "program changed it?), or it couldn't be written", (unsigned long long)(0x140000000ll + ServerSlotRva));
      return false;
    }
    if (!PatchSlot(ClientSlotRva, clientOriginal, (__int64)&hClientProperty))
    {
      PatchSlot(ServerSlotRva, (__int64)&hServerProperty, serverOriginal);
      _snprintf_s(why, whySize, _TRUNCATE, "the client characters' property slot (0x%llX) isn't the game's any more (another "
        "program changed it?), or it couldn't be written", (unsigned long long)(0x140000000ll + ClientSlotRva));
      return false;
    }
    g_Patched = true;
    util::log::Write("Pose: holding in place: on (the characters' property slots 0x%llX / 0x%llX pass through the tools)",
      (unsigned long long)(0x140000000ll + ServerSlotRva), (unsigned long long)(0x140000000ll + ClientSlotRva));
    return true;
  }

  // Under g_Mutex
  void PatchOff()
  {
    if (!g_Patched)
      return;
    bool server = PatchSlot(ServerSlotRva, (__int64)&hServerProperty, Base() + ServerOriginalRva);
    bool client = PatchSlot(ClientSlotRva, (__int64)&hClientProperty, Base() + ClientOriginalRva);
    g_Patched = false;
    if (server && client)
      util::log::Write("Pose: holding in place: off (the slots put back)");
    else
      util::log::Warning("Pose: holding in place: off, but a slot wasn't the tools' any more (%s%s): left as it is",
        server ? "" : "server", client ? "" : (server ? "client" : ", client"));
  }

  // Under g_Mutex: one let go
  void Clear(Entry& x)
  {
    x.Server.store(0, std::memory_order_release);
    x.Client.store(0, std::memory_order_release);
    if (g_Held.fetch_sub(1, std::memory_order_acq_rel) == 1)
      PatchOff();
  }

  void Reset(Entry& x)
  {
    x.ServerDrops = x.ClientDrops = x.ServerFrom = x.ClientFrom = 0;
    x.SetTransforms = x.TeleportSetTransforms = x.SetTransformFrom = 0;
    x.ServerFirst = x.ClientFirst = 0;
    x.ServerAskedRead = x.ClientAskedRead = false;
    x.ServerAskedWorld = x.ClientAskedWorld = false;
    x.ServerThread = x.ClientThread = 0;
    x.HeldAt = GetTickCount64();
    x.PassedAt = g_Passed.load();
  }
}

void place_hold::Init()
{
  g_Available = false;
  __int64 base = Base();
  char const* bad = nullptr;
  if (ReadQword(base + ServerSlotRva) != base + ServerOriginalRva)
    bad = "the server characters' property slot 0x141C3FCC0";
  else if (ReadQword(base + ClientSlotRva) != base + ClientOriginalRva)
    bad = "the client characters' property slot 0x141C3C770";
  else if (!Same(ServerOriginalRva, ServerThunkBytes, sizeof(ServerThunkBytes)) || !GoesTo(ServerOriginalRva, ServerHandlerRva))
    bad = "the server slot's jump 0x143925DD0";
  else if (!Same(ServerHandlerRva, ServerHandlerBytes, sizeof(ServerHandlerBytes)) ||
           !Same(ServerTailJmpRva, ServerTailJmpBytes, sizeof(ServerTailJmpBytes)) || !GoesTo(ServerTailJmpRva, PropertyTailRva))
    bad = "the server characters' property handler 0x143376E30";
  else if (!Same(ClientOriginalRva, ClientHandlerBytes, sizeof(ClientHandlerBytes)) ||
           !Same(ClientCtCmpRva, ClientCtCmpBytes, sizeof(ClientCtCmpBytes)) || !GoesTo(ClientOriginalRva + 0x13, ClientBaseRva))
    bad = "the client characters' property handler 0x143919960";
  else if (!Same(ClientBaseRva, ClientBaseBytes, sizeof(ClientBaseBytes)) ||
           !Same(ClientBaseTailJmpRva, ClientBaseTailJmpBytes, sizeof(ClientBaseTailJmpBytes)) ||
           !GoesTo(ClientBaseTailJmpRva, PropertyTailRva))
    bad = "the client characters' base property handler 0x1432275E0";
  else if (!Same(PropertyTailRva, PropertyTailBytes, sizeof(PropertyTailBytes)))
    bad = "the property handlers' tail 0x14318D640";
  if (bad)
    _snprintf_s(g_Why, sizeof(g_Why), _TRUNCATE, "%s isn't as the tools know it", bad);
  else if (!util::hooks::CharacterDtorsHooked())
    strcpy_s(g_Why, "the characters' destructors aren't hooked (a freed one couldn't be let go)");
  else
  {
    g_Available = true;
    g_Why[0] = 0;
  }
  if (g_Available)
    util::log::Write("Pose: holding a taken one in place: as read (the characters' property slots 0x141C3FCC0 / 0x141C3C770 and "
      "their handlers); used only while one is taken");
  else
    util::log::Warning("Pose: holding a taken one in place isn't available (%s): its own animation may take it back", g_Why);
}

bool place_hold::Available()
{
  return g_Available;
}

char const* place_hold::WhyUnavailable()
{
  return g_Why;
}

bool place_hold::Hold(__int64 server, __int64 client, char* why, size_t whySize)
{
  auto refuse = [&](char const* text) {
    if (why && whySize)
      strncpy_s(why, whySize, text, _TRUNCATE);
    return false;
  };
  if (!g_Available)
    return refuse(g_Why);
  if (server < 0x10000)
    return refuse("no server character");
  if (util::IsMecmpLoaded())
    return refuse("MECMP is in the game (it checks the game's code): not held");
  std::lock_guard<std::mutex> lock(g_Mutex);
  if (g_Mecmp)
    return refuse("MECMP came into the game: not held");
  for (Entry& x : g_Entries)
    if (x.Server.load(std::memory_order_relaxed) == server)
    {
      if (IsClientCharacter(client))
        x.Client.store(client, std::memory_order_release);
      return true;
    }
  Entry* slot = nullptr;
  for (Entry& x : g_Entries)
    if (!slot && !x.Server.load(std::memory_order_relaxed))
      slot = &x;
  if (!slot)
  {
    Chunk* added = new (std::nothrow) Chunk;
    if (!added)
      return refuse("out of memory");
    Chunk* last = &g_FirstChunk;
    while (Chunk* next = last->Next.load(std::memory_order_relaxed))
      last = next;
    last->Next.store(added, std::memory_order_release);
    slot = added->Entries;
  }
  Reset(*slot);
  slot->Client.store(IsClientCharacter(client) ? client : 0, std::memory_order_release);
  slot->Server.store(server, std::memory_order_release);
  g_Held.fetch_add(1, std::memory_order_acq_rel);
  char text[300] = "";
  if (!PatchOn(text, sizeof(text)))
  {
    slot->Server.store(0, std::memory_order_release);
    slot->Client.store(0, std::memory_order_release);
    g_Held.fetch_sub(1, std::memory_order_acq_rel);
    return refuse(text);
  }
  if (why && whySize)
    why[0] = 0;
  return true;
}

void place_hold::SetClient(__int64 server, __int64 client)
{
  if (!IsClientCharacter(client))
    return;
  std::lock_guard<std::mutex> lock(g_Mutex);
  for (Entry& x : g_Entries)
    if (server && x.Server.load(std::memory_order_relaxed) == server)
      x.Client.store(client, std::memory_order_release);
}

void place_hold::Release(__int64 server)
{
  if (!server || g_Held.load(std::memory_order_acquire) <= 0)
    return;
  std::lock_guard<std::mutex> lock(g_Mutex);
  for (Entry& x : g_Entries)
    if (x.Server.load(std::memory_order_relaxed) == server)
      Clear(x);
}

void place_hold::Forget(__int64 entity)
{
  // (both character destructors come here: the Pose window's lone bundle watches its characters' going, lock-free;
  // 2026-11-29, route T; the look kinds forget a character a take left in a look, or whose own look waits for the
  // missions, lock-free unless there's one: review A. Before the early return: nothing held here then)
  pose_lone::CharacterDestroyed(entity);
  pose_spawn::CharacterDestroyed(entity);
  if (!entity || g_Held.load(std::memory_order_acquire) <= 0)
    return;
  std::lock_guard<std::mutex> lock(g_Mutex);
  for (Entry& x : g_Entries)
  {
    if (x.Server.load(std::memory_order_relaxed) == entity)
      Clear(x);
    else if (x.Client.load(std::memory_order_relaxed) == entity)
      x.Client.store(0, std::memory_order_release);   // (its client copy gone: the server held on)
  }
}

bool place_hold::Read(__int64 server, Stats& out)
{
  out = Stats{};
  if (!server)
    return false;
  std::lock_guard<std::mutex> lock(g_Mutex);
  for (Entry& x : g_Entries)
    if (x.Server.load(std::memory_order_relaxed) == server)
    {
      out.ServerDrops = x.ServerDrops.load();
      out.ClientDrops = x.ClientDrops.load();
      out.SetTransforms = x.SetTransforms.load();
      out.TeleportSetTransforms = x.TeleportSetTransforms.load();
      out.SetTransformFrom = x.SetTransformFrom.load();
      if (x.ServerFirst.load(std::memory_order_acquire) == 2)
      {
        out.ServerFrom = x.ServerFrom.load();
        out.ServerAskedRead = x.ServerAskedRead;
        out.ServerAskedWorld = x.ServerAskedWorld;
        memcpy(out.ServerAsked, x.ServerAsked, sizeof(out.ServerAsked));
        out.ServerThread = x.ServerThread.load();
      }
      if (x.ClientFirst.load(std::memory_order_acquire) == 2)
      {
        out.ClientFrom = x.ClientFrom.load();
        out.ClientAskedRead = x.ClientAskedRead;
        out.ClientAskedWorld = x.ClientAskedWorld;
        memcpy(out.ClientAsked, x.ClientAsked, sizeof(out.ClientAsked));
        out.ClientThread = x.ClientThread.load();
      }
      out.Passed = g_Passed.load() - x.PassedAt;
      out.HeldAt = x.HeldAt;
      out.Client = x.Client.load();
      return true;
    }
  return false;
}

bool place_hold::AnyHeld()
{
  return g_Held.load(std::memory_order_acquire) > 0;
}

void place_hold::NoteSetTransform(__int64 entity, void* returnAddress)
{
  if (g_Held.load(std::memory_order_relaxed) <= 0 || !entity)
    return;
  for (Entry& x : g_Entries)
  {
    __int64 server = x.Server.load(std::memory_order_acquire);
    if (!server || (server != entity && x.Client.load(std::memory_order_acquire) != entity))
      continue;
    unsigned rva = RvaOf(returnAddress);
    if (rva == TeleportSetTransformReturnRva)
      x.TeleportSetTransforms.fetch_add(1, std::memory_order_relaxed);
    else if (x.SetTransforms.fetch_add(1, std::memory_order_relaxed) == 0)
      x.SetTransformFrom.store(rva, std::memory_order_relaxed);
    return;
  }
}

void place_hold::KeepOffForMecmp()
{
  if (g_Mecmp || !util::IsMecmpLoaded())
    return;
  std::lock_guard<std::mutex> lock(g_Mutex);
  if (g_Mecmp)
    return;
  g_Mecmp = true;
  for (Entry& x : g_Entries)
    if (x.Server.load(std::memory_order_relaxed))
      Clear(x);
  PatchOff();
  util::log::Write("MECMP is in the game: the Pose window's place holds are let go and its property slots put back (MECMP checks "
    "the game's code)");
}

bool place_hold::KeptOffForMecmp()
{
  return g_Mecmp.load();
}

void place_hold::Shutdown()
{
  std::lock_guard<std::mutex> lock(g_Mutex);
  for (Entry& x : g_Entries)
    if (x.Server.load(std::memory_order_relaxed))
      Clear(x);
  PatchOff();
}
