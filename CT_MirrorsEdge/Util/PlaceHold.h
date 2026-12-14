#pragma once

#include <Windows.h>

// A taken one held in place (2026-11-22; Research_Pose_Editor section 42): the made-once safehouse and Black November
// people and the story hubs' people are pinned to their spot by the game's own looping idle animations (a timeline's
// transform track on a character proxy writes the character's ControllableTransform property, 0x7C46EA68, every frame,
// attached to the animation prefab's locator) [read in data]. While the Pose window has one taken, those writes to that
// server character and its client copy are held back (skipped) - nothing of the game's is stopped or sent - by putting a
// pass-through in the two character classes' property handler slot (PamServerCharacterEntity's vtable slot 2,
// 0x141C3FCC0, and PamClientCharacterEntity's, 0x141C3C770), only while something is held. Released, the game's next
// write puts it at its spot again. Whether this keeps a taken one in place isn't tested in game (which realm's write moves
// the server body isn't known: the counts in Stats and the models' setTransform calls noted for the pair tell).
namespace place_hold
{
  struct Stats
  {
    unsigned ServerDrops, ClientDrops;           // the game's ControllableTransform writes held back, each side
    unsigned ServerFrom, ClientFrom;             // the first one's caller (an RVA in the game: its property dispatch)
    float ServerAsked[3], ClientAsked[3];        // the first held write's translation row (its value's 4 rows at [p + 8])
    bool ServerAskedRead, ClientAskedRead;
    // that row's space: the world when its w is the engine's world mark 0xAFAFAFAF (the handlers' cmp at 0x143376E91 /
    // 0x143227645), otherwise its parent's (the handlers then compose it with the parent chain 0x14314DF80 builds)
    bool ServerAskedWorld, ClientAskedWorld;
    unsigned SetTransforms, TeleportSetTransforms;   // the models' setTransform called for the pair (not by / by the teleport)
    unsigned SetTransformFrom;                   // the first such call's caller (not the teleport's), an RVA
    unsigned Passed;                             // ControllableTransform writes passed on for others since it was held
    DWORD ServerThread, ClientThread;
    ULONGLONG HeldAt;
    __int64 Client;
  };

  // Its byte checks (pose_spawn::Init). Available: they hold and the characters' destructors are hooked
  void Init();
  bool Available();
  char const* WhyUnavailable();
  // Any thread. Hold: the pair (client 0 or not a PamClientCharacterEntity: the server only) held back from now; false
  // (why says it) when not available, MECMP is in the game, 16 are held, or the slots aren't the game's any more.
  // SetClient: its client copy found later. Release: let go (the slots put back with the last one). Forget: a character
  // destroyed (the destructors' hooks): any hold of it let go. Read: its counts so far
  bool Hold(__int64 server, __int64 client, char* why, size_t whySize);
  void SetClient(__int64 server, __int64 client);
  void Release(__int64 server);
  void Forget(__int64 entity);
  bool Read(__int64 server, Stats& out);
  bool AnyHeld();
  // The models' setTransform (Hooks.cpp hModelSetTransform) called for entity, from returnAddress
  void NoteSetTransform(__int64 entity, void* returnAddress);
  // MECMP came into the game: everything let go, the slots put back (Hooks.cpp KeepBodyHookOffForMecmp)
  void KeepOffForMecmp();
  // Any thread: MECMP came into the game this session (holds refused from then on, even once it's gone)
  bool KeptOffForMecmp();
  // The tools going: the slots put back (before the hooks go off)
  void Shutdown();
}
