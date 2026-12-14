#pragma once

#include <Windows.h>
#include <vector>

// GAME > Pose window > Spawn (2026-11-22; Research_Pose_Editor_2026-11-08.md section 39): one of
// the level's own characters made by the game's own spawners (the replay's stand-ins, util::hooks::AskStandInFor with
// StandInOwner_Pose), put where the free camera looks with the game's own teleport, facing the camera, and left in the
// AI as its spawner makes it (the monster closets' squads start in stasis: they don't walk off or fight; others may
// not). While it has no enemy, its animation manager is set relaxed if it's ready (the game's own "enemy lost" step, the
// brain's slot 59; up to 5 times, 5 s apart), as KSEC streets does for its KSEC (a ready one stands stiff, with no
// idle moves [inferred from the names]). The Pose window then takes its pose (PoseEditor.cpp).
//
// Everything here that touches the game runs on the server's thread (faith_outfit's Server::update hook), the game's
// code checked byte for byte first (copies of the KSEC session's checks). The menu's side only asks and reads.
namespace pose_spawn
{
  // The code it relies on, checked (Main::Initialize, after pose_editor::Init)
  void Init();
  bool IsAvailable();
  char const* WhyUnavailable();

  // The templates the level's spawners have now (any thread): noted by the server's update about once a second while
  // watched (Watch, from the menu while it shows them)
  struct Kind
  {
    char Name[128];       // the spawn template's full name
    char Short[96];       // its last part, without "SpawnTemplate_"
    int Spawners;         // the level's spawners of it
    int On;               // ... switched on
    int WithRoom;         // ... on, with room for one more, with no lifetime limit (the only ones a plain spawn asks)
    int Limited;          // ... on, with room, with a lifetime limit or a linked or unread MaxCount (never asked)
    int Unsure;           // ... of those, a linked or unread MaxCount
    int UnlimitedFull;    // ... on, with no lifetime limit and no room now
    int UnlimitedOff;     // ... switched off, with no lifetime limit
  };
  int Kinds(Kind* out, int most);
  void Watch(bool on);

  // One asked for (any thread): of that template, its feet at place, facing (x, z) on the ground. Its id, 0 refused
  // (why then says it). One is made at a time (a spawner's request is one flag of the game's, and their client copies are
  // told apart by place): one asked meanwhile, or while the queue waits (CountsNow's Wait), is State_Queued, its zone, set
  // or world held when it starts. zone (if given):
  // its home zone's bundle name in that layer's streamer (pose_zones::Layer_...), brought in first and held while the
  // spawn lives (PoseZones.h; at most pose_zones::MaxZones zones for all spawns). world (if given, 2026-11-23, route W):
  // a mission kind made only by its mission's world (pose_spawn_catalog::Worlds[].Mission, its kind one of that world's
  // Spawners): the world wanted while the spawn lives (replay_assetlog::WantPoseWorld: the server's update brings it in
  // once its gates pass, and lets it go 2 s after its last spawn goes), the spawn made by that world's own spawner of it
  // (fenced from the others), and taken out of the level if the world goes first. One world at a time. Not tried in game
  // lone (if given, 2026-11-29, route T: NotOffered_Decompile_2026-11-29 design B1): a kind whose bundle is loaded by
  // itself (pose_spawn_catalog::Lones[lone], with a donor; templateName its Template): the server's update asks for it
  // once its gates pass (no loading screen, Faith spawned, no mission running, starting or stopping, none of its missions'
  // worlds in, the job queue under half full, no time jump in 10 s, the replay holding no bundles; the commit:
  // pose_lone::AskBundle), then lends its template to a donor spawner (pose_lone's checks and fence) and asks that
  // spawner for it; taken out if the bundle is lost, a mission starts, the commit falls or the game's window is asked to
  // close. Its bundle is let go by pose_lone's own order once nothing made from it is left. Several at once, of one
  // bundle or several; it stays queued while no donor spawner is free, or its bundle is being let go. Not tried in game
  // A plain spawn asks only a spawner util::hooks::SpawnerRulesNow allows (no lifetime count used up); Sentinel by
  // pose_lone::AskInMemory; route W only while replay_assetlog::PoseWorldStreamOutSaves reads 0
  int Spawn(char const* templateName, float const* place, float const* facing, char* why, size_t whySize,
    char const* zone = nullptr, int zoneLayer = 0, char const* world = nullptr, int lone = -1);
  // Diagnostics (any thread, 2026-11-29): a Lones row's bundle loaded by itself and checked, then let go 5 s later
  // (alt: its other row, asked instead when lone's parent isn't in; -1 none); nothing spawned. The server's update asks
  // for it once the gates above pass. False refused (why). LoadTestNote: its last word ("" none): the gates' refusal, or
  // pose_lone's line on it
  bool LoadTest(int lone, int alt, char* why, size_t whySize);
  void LoadTestNote(char* out, size_t size);
  // The menu's word on a spawned one's client copy (0: not found): the next queued one may start; a lone spawn's let-go
  // waits for its destructor
  void SpawnClient(int id, __int64 client);

  // Taking the game's own (2026-11-22, Research_Pose_Editor section 41): a made-once or open-world kind (the game
  // makes one itself, as its zone or character set loads). Take: its zone (props bundle name) or its character set (its
  // camera trigger's Flags) brought in and held, the game's own one found there (the nearest of its kind's places in
  // the data), its place as the game had it read, then put as a spawn is (not relaxed); Remove gives it back where the
  // game had it, then lets go of the zone or set. Never taken out by the tools. TakeClient: the menu's word on its
  // client copy while it's State_Found (1 found and free, 0 none found, -1 a replay or a Dash ghost poses it: left as
  // it is). TakeAvailable: the reads it needs as known; TakeSetsAvailable: the sets can be held in (the camera
  // triggers' code).
  // The story places (2026-11-23, design_notoffered section 3): setFlags may also be ANY row of a story group (the
  // layer56 hubs and the Lair: pose_spawn_catalog::Groups[].Story; its group is what counts): no hold is made in Take;
  // the server's update chooses the group's row at run time (its trigger on, held in by the tools' table, its story
  // guard passing; the missions and their worlds clear: story_reads::StoryPlaceClear), then holds it in. A row never
  // held (Icarus's #10, Mode 0 in both tables: its trigger's OnLeave sends an event into Back in the Game's world,
  // read in data to go on to a story write) is passed over with its reason at his states 5-6, as #58 at 8 is.
  // storyOff: the Pose window's per-session tick "Also the places the story has off": with it, when none of the
  // group's triggers it may hold is on, its Set_Enable row is switched on by the tools if it reads off
  // (util::hooks::EnableCharacterSet: story-wrong) and switched off again at the let-go unless the story has it on by
  // then (the tick is kept only for a group with such a row). A story place is let go only once its guard flag allows
  // it (Plastic's place writes her state 0 when it streams out at 3; layer56 #58's OnLeave writes Icarus's 0 at 8
  // [read in data]) and, for a row whose OnLeave also sends an event into a mission's world
  // (pose_spawn_catalog::Sets[].LetGoMission: Plastic's #30 into Grid Node Anchor's), once that mission alone reads
  // clear (story_reads::MissionWorldClear: not running, being started or stopped, its worlds out): kept in meanwhile,
  // re-read every 2 s, but only while the tools can hold it: not through a loading screen, Faith's death or respawn, or
  // the game's exit, when it may stream out and the game may then write the state (0) or send that event. Not tried
  // in game yet.
  // The game's own looks (2026-11-29, NotOffered_Decompile_2026-11-29 design A): lookKind (if given) one of
  // pose_spawn_catalog::Looks[].Kind (Birdman (sitting), Icarus (injected, collision)), templateName then its TakeKind.
  // The take is route H's (its person taken from his place as above); while it's found and not moved yet, the server's
  // update has the look's own ServerCustomizeCharacterEntity (noted as the game makes it: NoteCustomizeEntity, from
  // faith_outfit's constructor hook; reads only, any thread) sent the game's Apply (faith_outfit::SendApplyTo), once
  // its guards pass: the entity live and only one, his player link 0, he the last character of the spawner it reaches,
  // his customization as the tools know it, no mission (read again right before), he isn't in it already; then his
  // parts read again, his client copy's rebuild waited for (3 s), and only then is he put in place. His own look goes
  // back before he's given back: Birdman's by his habitat's own give-back entity, Icarus's by a cleared copy of the look
  // his spawn gave him through the game's applyCustomization (LookBackAvailable; [Pose] LookBackByCopy), else he keeps
  // it until his place loads him again. While a mission runs, starts or stops, or its world is in, at the give-back
  // (or that can't be read), nothing is sent: the take ends with that why and his own look goes back once the missions
  // allow it (read each second while he lives, no take holds him and no loading screen is up; Look_Waiting). A take of
  // him in a look a former take left on puts his own look back at its own give-back. Not tried in game.
  bool TakeAvailable();
  char const* WhyTakeUnavailable();
  bool TakeSetsAvailable();
  int Take(char const* templateName, float const* place, float const* facing, char* why, size_t whySize, char const* zone,
    unsigned setFlags, bool storyOff = false, char const* lookKind = nullptr);
  bool LookAvailable();
  bool LookBackAvailable();            // (Icarus's: the code as known and the config switch on)
  char const* WhyLookUnavailable();
  void NoteCustomizeEntity(__int64 entity);
  void SetLookBackByCopy(bool on);     // [Pose] LookBackByCopy (default on), read by pose_editor::ReadConfig
  bool LookBackByCopy();
  // Both characters' destructors (place_hold::Forget, any thread, lock-free unless a take left one in a look or his
  // give-back waits): that character forgotten by the look kinds' notes
  void CharacterDestroyed(__int64 entity);
  enum LookState { Look_None = 0, Look_Dressing, Look_On, Look_Worn, Look_Back, Look_Left, Look_Waiting };
  // A row's camera trigger (pose_spawn_catalog::Sets[row]) as last read (-1 not set up / not read, 0 off, 1 on),
  // refreshed every 2 s while the Spawn list is watched (any thread; all -1 again at a loading screen)
  int SetTriggerState(int row);
  void TakeClient(int id, int verdict, __int64 client = 0);
  // Its client copy matched later (after it was put; the menu's fallback by place): held in place too
  void TakeClientLate(int id, __int64 client);

  enum State { State_None = 0, State_Asking, State_Making, State_Placing, State_Placed, State_Failed, State_Gone,
    State_Found, State_GivingBack,     // (Found: a taken one, its client copy looked for; GivingBack: being put back)
    State_Queued, State_TakingOut };   // (Queued: asked, holding nothing yet; TakingOut: removed, its character going)
  struct Info
  {
    int Id;
    int State;
    char Template[128];
    char Message[256];    // what it's doing, or why it failed or went
    __int64 Server;       // its server character (State_Placing, State_Placed), 0 else
    float Wanted[3];      // where it's put (its feet)
    float Place[3];       // where its server character is (State_Placed)
    ULONGLONG AskedAt;
    ULONGLONG PlacedAt;   // GetTickCount64 when it was found where it was put
    int Stasis;           // its AI's stasis byte at the last read (1 in stasis, 0 not, -1 not read)
    int Ready;            // its animation manager's ready byte at the last read (1 ready, 0 relaxed, -1 not read)
    bool Taken;           // the game's own, taken (Take): given back, never taken out
    bool Alive;           // a taken one that the game didn't destroy (given back, or left to the game); false else
    float Origin[3];      // a taken one: where the game had it
    char Home[48];        // a taken one: its zone or set
    int Control;          // a taken one: its spawner's take-control flag (1 set, 0 not, -1 not read)
    char Look[48];        // a take with a look kind: the look's Ccd while it's being put on, on, worn already, left on or
                          // waiting for the missions to be taken off ("" else)
    int LookState;        // Look_...
    bool LookByTools = false;   // his own look is put back at his give-back (the tools dressed him, or a former take
                                // left this look on and his own is known)
    int Lone = -1;        // a lone spawn's pose_spawn_catalog::Lones row (-1 none: also an Info made with {})
    int NoAi = 0;         // made with no AI player: util::hooks::StandInNoAi_... (0: it has one, or it isn't made)
    int QueuedAhead = 0;  // State_Queued: the ones made before it
  };
  // By Id; the live and queued ones, and the last 64 failed or gone
  void List(std::vector<Info>& out);
  int List(Info* out, int most);
  bool Get(int id, Info& out);
  struct Counts
  {
    int InLevel, NoAi;    // in place; of those, with no AI player
    int Queued, OnItsWay, TakingOut, GivingBack, Ended;
    char Wait[256];       // why the queue waits ("": it doesn't)
  };
  void CountsNow(Counts& out);
  // Why one was made with no AI player (a row's words), "" for StandInNoAi_No
  void NoAiText(int noAi, char* out, size_t size);
  // One is on its way (asked, being made or put in place)
  bool Busy();
  // Out of the level by the server's next updates, 16 in each (the Pose window lets go of its pose first); a queued one
  // is cancelled; Forget: a failed or gone one out of the list
  void Remove(int id);
  void RemoveAll();
  void CancelQueued();
  void Forget(int id);
  void ClearEnded();
  // A server character this made (lock-free, any thread: the hooks' own list of them)
  bool Owns(__int64 serverCharacter);

  // When the server's update last ran (GetTickCount64; 0 never; whether it runs while time is frozen isn't known)
  ULONGLONG LastServerUpdate();

  // From the server's update (faith_outfit's Server::update hook), on its thread
  void ServerUpdate();

  // The game's quit (Main.cpp: WM_CLOSE, or the hang watch at the game's own quit): the time stored, lock-free; Spawn and
  // Take refused from then. Quitting (any thread): the game's quit seen, or 2 s after a blind WM_CLOSE till cancelled
  enum { Quit_Window = 0, Quit_Game = 1, Quit_WindowBlind = 2 };
  void QuitAsked(int how);
  bool Quitting();
  // The hang watch's thread while the game quits (ending: it ends the stuck quit now): a CT.log line while some aren't
  // done yet, or none was marked as the server hasn't updated (lock-free; dropped if the log is busy)
  void QuitProgress(int seconds, bool ending);
  // Diagnostics (hSpawnerCtor's thread, lock-free): a spawner made at a female side-mission giver's set spawner place,
  // noted for ServerUpdate to log; one relaxed load when Diagnostics is off
  void SpawnerBorn(__int64 spawner, __int64 data);
}

// The game's AI players [read in image]: its player manager gives a spawner one only while fewer than its cap are in use;
// at the cap the character is made with none. The Pose window's leave the last AiReserve to the game's own: one heli
// drop's 12 spawners and one capped AI pool's 10
namespace pose_limits
{
  const int AiReserve = 22;
  struct AiRead
  {
    int Count, Cap;             // in use; Total - Reserved, as the game takes it
    unsigned Total, Reserved;
  };
  bool CodeKnown();
  // The server's thread; false: not read (a list being changed reads so too)
  bool AiPlayersNow(AiRead& out);
  // One more from that manager would take one of the last AiReserve (false: not read)
  bool InReserve(__int64 manager);
  // The top of the server's update (util::hooks::ReplayServerUpdate): the reads below, and their CT.log lines
  void ServerUpdate();
  struct Shown
  {
    bool Read;                  // Count and Cap are
    int Count, Cap;
    int Characters, NoAi;       // in the spawners' lists (0: not noted now); the tools' with no AI player
    int Extras, GameFloods;     // extra ones with no AI taken out so far; the game's spawners left asking now
  };
  void ShownNow(Shown& out);    // (any thread)
}

// Util/Hooks.cpp's side of the plain spawns' rules (declared here, not in Util.h). Server thread, no tools lock held
namespace util
{
  namespace hooks
  {
    // A spawner a plain Pose spawn or KSEC in the streets may ask (Rules_Yes) or why not (SpawnerRulesVerdict's order)
    enum { Rules_Yes, Rules_Limit, Rules_Unsure, Rules_Cancelled, Rules_AutoOn, Rules_OnWay, Rules_NotRead, Rules_Mission,
      Rules_Story, Rules_PlaceUnknown, Rules_NotLive, Rules_Count };
    struct SpawnerRules
    {
      bool Live;
      int MaxCount;          // as its CanSpawn reads it (INT_MIN: not read)
      bool Unlimited;        // below 0, the cell's own value, no property connection
      int AutoCancel;        // Util/Hooks.cpp's AutoCancel_... (AutoCancelNow)
      int AutoSpawn;         // 1 on, 0 off, -1 not read (FromData: its data's byte only)
      bool FromData;
      int Flags;             // + 0x108, -1 not read
      int Where, World;      // Util/Hooks.cpp's SpawnerIn_...; its mission world's index (SpawnerIn_Mission), else -1
      int Listed;            // its list's size, -1 not read
      int SpawnCount;        // + 0xF4, -1 not read
      int AiKind;            // -1 (SpawnerRulesNow leaves it to its caller's SpawnAiKind)
      int Bit9;              // its [+ 0x18] bit 9 (the save's SpawnerCreates filter): 1 set, 0 clear, -1 not read
      bool Story;            // a SubWorldData holding it is one of story[] (case-blind)
      char Holder[160];      // its innermost SubWorldData's name ("" none)
      char Mission[96];      // SpawnerIn_Mission: its mission's name
      char WhereWhy[96];     // SpawnerIn_NotRead: why the missions' worlds weren't read
    };
    // Reads, plus the game's AutoSpawn getter chain once (0x143149080, 0x1446BD7D0, 0x142A424B0)
    int SpawnerRulesNow(__int64 spawner, char const* const* story, int storyCount, SpawnerRules* out);
    int SpawnerRulesVerdict(SpawnerRules const& r);   // (the order alone, on what was read)
    // SpawnersOfTemplate's list with no lifetime limit (Unlimited) only; limited / unsure (if given): those left out
    int PoseSpawnersOfTemplate(char const* templateName, __int64* out, int most, int* busy, __int64* busyOut, int* limited,
      int* unsure);
    // ListSpawnTemplates' list with the count a plain Pose spawn may ask (Unlimited: on, with room, no lifetime limit);
    // Limited, Unsure: on with room with a lifetime limit, or with a linked or unread MaxCount
    struct PoseTemplateRoom
    {
      char Name[128];
      int Spawners, On, WithRoom, Unlimited, Limited, Unsure, UnlimitedFull, UnlimitedOff;
    };
    int ListPoseSpawnTemplates(PoseTemplateRoom* out, int most);
    // 0x143386A40's value for the spawner (its handler's ask before the AI pool; slot 40's AI player request is made
    // for 1, skipped for 0, 2 and 3 [read in image]), -1 not read (another vtable, a fault, the code not as known)
    int SpawnAiKind(__int64 spawner);
    // That stand-in still the hooks': wanted, asked, made, being taken out, or cancelled with its spawn on its way
    bool StandInLeft(int id);
    // Why a made stand-in has no AI player: the reserve, the game's cap, or its AI kind is 0
    enum { StandInNoAi_No = 0, StandInNoAi_Reserve, StandInNoAi_Cap, StandInNoAi_Kind0 };
    int StandInNoAi(int id);
    // The AI player hooks are in: one asked for in the reserve is made with no AI player, and a denied one is seen
    bool AiHooksOn();
    struct CharacterCounts
    {
      ULONGLONG NotedAt;        // Listed's (GetTickCount64)
      int Listed;               // in the noted spawners' lists
      int NoAi, PoseWithAi;     // the tools' with no AI player; the Pose window's with one
      int Extras, GameFloods;   // as pose_limits::Shown's
    };
    void CharactersNow(CharacterCounts& out);
    // The index the spawner's next character gets (next, + 0xF4 & 0x7F) against its live ones': unread: those not read
    enum { IndexNow_Free, IndexNow_Taken, IndexNow_Unsure, IndexNow_NotRead };
    int SpawnerIndexNow(__int64 spawner, int* next, int* unread);
    // The AI pool's picks of the Pose window's held back so far: the gate's, the trim's, another's
    void PoolPicksHeld(unsigned* held);
  }
}
