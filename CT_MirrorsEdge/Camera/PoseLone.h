#pragma once

#include <Windows.h>
#include <vector>

// GAME > Pose window > Spawn: a kind's bundle loaded by itself (route T). Any number held at once, one loaded at a
// time (the game's loader takes two loads: one stays the game's), each asked for through the game's own sub-level
// bundle loader (as the replay's bundles are: ReplayBundles.cpp's hook on the loader's update calls BeforeLoaderUpdate
// / AfterLoaderUpdate on the game's main thread), with the request the game makes for that sub-level (kind 1, heap
// Parent / 0 KB / grow, its parent compartment, the SubLevelPreload's priority). Once in, its spawn template is found
// in the bundle's own partition registry and checked (its type, name, look, weapon, the game's network registry and
// its parts list knowing them). No entity of the bundle is made: a kind (each has donors,
// pose_spawn_catalog::Lones[].Donors) is made by one of the level's own spawners whose data object the kind's template
// is lent to for its characters' lives, or till another kind with no free donor takes that spawner over (HandOver: the
// earlier ones stay) (the data's Template field, + 0x198, swapped by compare-exchange; that spawner
// fenced from the tools' other choices). The kinds whose look needs another skeleton than the donor's (Lones[].LendBody)
// get their own body, found in the same bundle, lent with it (the data's Blueprint, + 0x18): the template first, then the
// body, put back the other way round. Several spawns, and several kinds of one bundle (Lones[].AlsoIn too), use one
// held bundle (JoinBundle); several characters come from one lent spawner (JoinLend), a second kind from another
// donor. A load over BigLoneMiB needs more commit left and a quiet job queue, one of more than 512 chunks the tools'
// full-queue hook (AskBundle). A lend ends at once when its last ask makes no character (EndLend), else once the
// server and client copies of all the tools' own characters of it are destroyed (a client copy the menu named but not
// seen destroyed: 10 s after the server copy, said); characters the game made from the lent spawner meanwhile (a new
// one at a gone one's address too, once that address was seen out of its lists) keep the bundle in till they're gone
// too, and a weapon only it has (KeepForWeapon), or a body lent from it (SetOwnBodyKeep), till a loading screen with
// its donor destroyed. It isn't let go while a donor's data still reads what was lent from it. Once neither the server
// nor the client has a level (its unload waits for every bundle), what holds one is over. Then
// weather::WorldGoing, and 1 s later the one release. The release order is this file's own (pose_spawn only says which
// spawn is done with the bundle: ReleaseBundle), so a spawn forgotten from the list can't end it. Nothing is written
// to the story or the save. Tried in game: seven kinds on the Protector's body, and the tests of three small bundles;
// no lent body yet.
namespace pose_lone
{
  // The code it relies on (pose_spawn::Init): ReplayBundles' loader code but its update's prologue (hooked by
  // ReplayBundles itself before this runs), the bundle key, the loader's loads-in-flight cap, the registry pump, the
  // network writer's no-write path, the network registry's check, the templates' and looks' types, the spawners' getters,
  // a spawn's and its client copy's body reads, the level's reads
  void Init();
  // config.ini's [Pose] OwnBodies (any thread): whose own body is lent with the template: 0 none, 1 Cat's, 2 all six
  // kinds' (the start's); OwnBodyKeep: a bundle a body was lent from is kept till the level is reloaded or left (the
  // start's), false let go as the others
  void SetOwnBodies(int which);
  void SetOwnBodyKeep(bool keep);
  // config.ini's [Pose] HandOver (any thread): a lent spawner may be handed over to another kind (the start's); false: one
  // with no free donor waits till a lent one's characters are gone
  void SetHandOver(bool on);
  bool Available();               // (and replay_bundles::Available())
  char const* WhyUnavailable();
  // A kind with a donor (a spawn: its template lent) needs the characters' destructor hooks too (util::hooks::
  // CharacterDtorsHooked: the lend's only word that its character went): nullptr when they're in, else why not (any
  // thread; the Diagnostics test needs neither: it makes no character). Review FINAL 3
  char const* WhyNoLend();

  // ReplayBundles.cpp's hook on the game's bundle loader's update (the game's main thread): asks and releases before
  // the game's update, the is-in polls, the find and its checks, the 1 s re-checks after it
  void BeforeLoaderUpdate(__int64 loader);
  void AfterLoaderUpdate(__int64 loader);

  enum { Bundle_None, Bundle_Waiting, Bundle_Asked, Bundle_Checking, Bundle_In, Bundle_Failed, Bundle_Going, Bundle_Gone,
    Bundle_Lost };
  // The server's thread (pose_spawn): a bundle asked for (lone: a pose_spawn_catalog::Lones row; alt: its other row, -1
  // none: what a spawn of a row with a parent loads, and a test with that parent not in; test: the Diagnostics load test,
  // let go 5 s after it's in;
  // spawn: the pose_spawn id, 0 none; before: the 23 story flags read now, story_reads' order, for the after-read).
  // Its handle, 0 refused (why says why), -1 not now: that bundle is held already and can't be joined (its key is its
  // name's: never asked for twice). It waits while another loads; a test only while nothing else is held
  int AskBundle(int lone, int alt, bool test, int spawn, int const* beforeStatus, int const* beforeValue, char* why,
    size_t whySize);
  // The server's thread: a Lones[].InMemory row (Sentinel): no bundle; its template taken from a live heli-drop spawner
  // and lent to a donor of the same SubWorldData (CheckDonor). Its handle, 0 refused (why)
  int AskInMemory(int lone, int spawn, int const* beforeStatus, int const* beforeValue, char* why, size_t whySize);
  // The server's thread: that row's spawn uses a bundle with its template that's in and checked (an in-memory row: its
  // template already found), not stopped or let go, nor kept as not all made from it are watched: its handle, 0 none.
  // Another kind of that bundle is found and checked first (BundleNow with its spawn: Checking)
  int JoinBundle(int lone, int spawn);
  struct BundleInfo
  {
    int State;                    // Bundle_...
    int Row;                      // the Lones row whose bundle it is (asked for, or to be)
    unsigned short Compartment;
    __int64 Template, Look, Weapon;
    int Loads;                    // the game's own loads in flight while it waits for the loader
    char Behind[64];              // the tools' own load it waits for, "" none
    double Seconds;               // since it was asked for (Waiting, Asked) or since it came in (Checking, In)
    // its spawn is to be taken out (StopWhy): a mission, the commit, the bundle lost, quit; another spawner sharing the
    // data of the one it was made from
    bool Stop;
    char StopWhy[300];
    bool Lent;                    // a template of it lent to a spawner now
    int Watched;                  // the characters made from the lent spawners, the tools' own with them, not gone yet
    int Users;                    // the spawns that use it
    // kept till the level is reloaded or left: a loading screen with its donor destroyed, or no level (another spawner
    // found sharing its data, one made from the lent spawner couldn't be watched, or its weapon can be left in the
    // world), and till nothing made from it is left; false once both are seen and its release is under way
    bool KeepToUnload;
    // while KeepToUnload, what it's still kept till (static words; nullptr else): "the level is reloaded or left", "a
    // loading screen" (its donor destroyed already) or "its donor spawner is destroyed" (a loading screen seen since it
    // was kept and its lend ended: one seen while lent doesn't count); the characters made from it come on top (Watched)
    char const* KeptTill;
    // it was kept for a sharer or one not watched at some time: more may have been made from it than Watched counts, and its
    // release waits only for the watched ones; still true once the keep is over
    bool NotAllWatched;
    char Why[300];                // Failed, Lost, Gone: why
    bool InMemory;                // an in-memory row's: no bundle, nothing let go (AskInMemory)
    float LargestMiB;             // this session's largest load that came in, 0 none
    double LargestSec;
  };
  // spawn: the one asking, for its own kind's state (Failed: only its kind) and its lend's Stop
  bool BundleNow(int handle, BundleInfo& out, int spawn);
  // Any thread: that spawn is done with it (once; its why for the log). The release follows this file's own order once none
  // uses it
  void ReleaseBundle(int handle, int spawn, char const* why);

  // The lend (the server's thread, pose_spawn's donor choice). CheckDonor: one of the level's spawners the kind's
  // template may be lent to (the design's donor rules: its type, on, its data's body and template, no Template2/3, no
  // property connections, index 0/1, AutoSpawn off, MaxCount below 0 with no link, room at once, no spawn on its way, no
  // character but ones a hand-over leaves there, one of the known places, the same weapon, its field writable; with a body to lend, slot 39 giving it none,
  // that field writable too and the body of its own one's types); false with why. Lend: fenced alone (it must be the only
  // live spawner of its data object) and its data's Template, then its body, swapped; false with why (nothing left
  // changed). LentTo: the index-th spawner its kind's template is lent to now, 0 no more; JoinLend: one more character from
  // that one (on, its field the lent one, no spawn on its way, room at once), false with why. LendAsked / SpawnMade /
  // SpawnClient: the stand-in asked of it, the server character it made, its client copy (0: not found). EndLend: its ask
  // made no character; what's lent put back at once and the fence dropped when no other uses that lend. (A lent body is put
  // back early only once each character made from it has its client copy, 5 s at most, but at once with its bundle
  // lost, its spawner going or the level gone)
  struct DonorRead
  {
    __int64 Spawner, Data, Template;
    int MaxCount, Index;
    int Instance;          // its #N in the heli drop's prefab (its place's, for the log)
    bool Out;              // one of its donors, with a character out
    float Place[3];
    char Body[96], Name[128];
    __int64 Holder;        // its innermost SubWorldData (the city alert's; an in-memory row's: the source's)
    __int64 Blueprint;     // its data's body (Body: its name)
    __int64 LendBody;      // the kind's own body checked against it, 0 none to lend
    __int64 GivenBody;     // what its slot 39 gave (a property connection's body)
    unsigned BodyPage;     // the protection of its data's body field's page
  };
  bool CheckDonor(int handle, int spawn, __int64 spawner, DonorRead& out, char* why, size_t whySize);
  // The same checks before its bundle is asked for (but its weapon's and its source's sub-level's); busy: DonorRead::Out
  bool DonorFree(int lone, __int64 spawner, char* why, size_t whySize, bool* busy = nullptr);
  bool Lend(int handle, int spawn, DonorRead const& donor, char* why, size_t whySize);
  __int64 LentTo(int handle, int spawn, int index);
  bool JoinLend(int handle, int spawn, __int64 spawner, char* why, size_t whySize);
  // The lent spawners of that row's donors that may make its kind now though another's is lent to them (the server's
  // thread): every character they list the tools' own, its client copy made and linked for 1 s, and no heli drop of the
  // game's for 60 s; the best first. why: why the last one may not, "" none is lent or [Pose] HandOver is off
  std::vector<__int64> HandOvers(int lone, char* why, size_t whySize);
  // One of them put back to its own template and body for that spawn's kind, its fence kept (CheckDonor and Lend come next,
  // in the same update); what it made stays, each with its own bundle held. False with why, nothing written
  bool HandOver(int handle, int spawn, __int64 spawner, char* why, size_t whySize);
  // How many characters a spawner lists now, -1 not read (the server's thread)
  int LivingAt(__int64 spawner);
  void LendAsked(int handle, int spawn, int standIn);
  void SpawnMade(int handle, int spawn, __int64 server);
  void SpawnClient(int handle, int spawn, __int64 client);
  void EndLend(int handle, int spawn, char const* reason);
  // LendOver: its part of the lend ends as at its spawn's end (once nothing made from the lent spawner is left), its bundle
  // kept
  void LendOver(int handle, int spawn, char const* why);
  // The server's thread, each update (pose_spawn::ServerUpdate, before its steps): the lend's checks (its Template, its
  // data shared, the characters made from it), the put-back, the release order, the missions, the after-read
  void ServerUpdate();

  // The game's destructors, lock-free where they're called: a spawner (Util/Hooks.cpp's hSpawnerDtor: a lent one's
  // Template put back before its data can go), a server or client character (place_hold::Forget, from both of them)
  void SpawnerGoing(__int64 spawner);
  void CharacterDestroyed(__int64 entity);
  // The server's thread, before a spawner makes one with no player (Util/Hooks.cpp's hSpawnerMake): the game's own ask of a
  // lent spawner ends that lend first, what it made lives on; its ask of another spawner of the same prefab (a heli drop's
  // other seats) ends a lent body's lend too, unless one is on its way from it or the ask is the tools' own (toolsAsk). True
  // (canWait only): not now, a client copy of the lend isn't known for 1 s yet (5 s at most); asked again at the next update
  bool GameSpawns(__int64 spawner, bool canWait, bool toolsAsk);
  // The server's thread, before the tools destroy an extra character with no AI (no tools lock held): one of a lent
  // spawner's goes into its watch, so its bundle waits for its destructor; whether it's a lent spawner's
  bool WatchOrphan(__int64 spawner, __int64 character);

  // Main.cpp's window procedure: WM_CLOSE (windowClosing false: a spawn from a bundle taken out, the order let run while
  // the game still updates; no bundle asked for after it, till ServerUpdate sees the game's server still updating 10 s
  // later with no WM_DESTROY and pose_spawn not quitting (a blind close: 30 s): a cancelled close) and WM_DESTROY
  // (true: whether its release was made, in CT.log)
  void QuitAsked(bool windowClosing);

  // The level now, as the game's main loop reads it: the sides that have one, and the server's unload asked; each side's is
  // 0 from its entities' destruction till the next level is in. Level_Unread: not as known. The server's and the main
  // thread
  enum { Level_Unread = -1, Level_Server = 1, Level_Client = 2, Level_Unloading = 4 };
  int LevelNow();

  // Any thread. Busy: a bundle or a template from memory is asked for, held or being let go; LoadInFlight: one of the tools'
  // own is being loaded; DonorsLent: how many of that row's kind of donor (DonorWord) are lent to. KeptToUnload: no more are
  // made of that row's bundle till the level is reloaded or left (till: BundleInfo::KeptTill's static
  // words, nullptr else)
  bool Busy();
  bool LoadInFlight();
  int DonorsLent(int lone);
  bool KeptToUnload(int lone, char const** till = nullptr);
  // Any thread, the rules as set now. OwnBody: that row's kind is made on its own body (false: none to lend, or switched
  // off by SetOwnBodies). KeptWhy: why the bundle of one made is kept till the level is reloaded or left (static words, as
  // in "its bundle stays in till the level is reloaded or left (...)"), nullptr it's let go
  bool OwnBody(int lone);
  char const* KeptWhy(int lone);
  // Any thread. AltRow: a row's other one (Entries[].LoneAlt), -1 none; LoadRow: the one a spawn of it loads. JoinableNow: a
  // spawn of it would use a bundle held already (label: that bundle's, static). NoQueueGuard: its load has too many chunks
  // without the tools' full-queue hook, which isn't in
  int AltRow(int lone);
  int LoadRow(int lone);
  bool JoinableNow(int lone, char const** label = nullptr);
  bool NoQueueGuard(int lone);
  // The server's thread: what a spawn of that row would do now. Ask: ask for its bundle (or its template from memory); Join:
  // use the one held, a donor still to be lent to; Lent: one more from a spawner lent its template already. Held (its
  // bundle's, not to be joined) and Loading (another's load): it waits, text says for what
  enum { Row_Ask, Row_Join, Row_Lent, Row_Held, Row_Loading };
  int RowNow(int lone, char* text, size_t size);
  // A line on a Diagnostics test held, else on the newest one held, else on the last, "" none
  void StatusText(char* out, size_t size);
}

// Util/Hooks.cpp's side (2026-11-29; declared here: Util/Util.h isn't this build's file to change): one live spawner
// fenced under key (the fence made, closed, if it isn't there), and how many live spawners share its data object, itself
// counted; -1 not a live spawner, or no room for another fence. Called again for an already fenced one, it fences
// nothing more and gives the count now
namespace util
{
  namespace hooks
  {
    int FenceOneSpawner(int key, __int64 spawner);
    // One spawner let out of that fence, the fence itself dropped with its last one
    void UnfenceOneSpawner(int key, __int64 spawner);
    // FenceOneSpawner's count, nothing fenced
    int SpawnersSharingData(__int64 spawner);
    // Whether a spawner is in the fence of that key now (under the spawners' lock; a spawner may be in two fences)
    bool IsInFence(int key, __int64 spawner);
    // (server thread, reads only, outside pose_lone's lock) The live spawners of Template templateName (case-blind,
    // null any) placed (data + 0x50) within slack of place per axis (null anywhere), with innermost SubWorldData, name
    struct SpawnerHit
    {
      __int64 Spawner, Data, Template;
      float Place[3];
      __int64 Holder;
      char HolderName[160];
    };
    int LiveSpawnersMatching(char const* templateName, float const* place, float slack, SpawnerHit* out, int most);
    // (the same thread and reads) That very spawner, when it's in the spawners' list now and reads as a character
    // spawner, as a hit of LiveSpawnersMatching; false not
    bool LiveSpawnerHit(__int64 spawner, SpawnerHit& out);
  }
}
