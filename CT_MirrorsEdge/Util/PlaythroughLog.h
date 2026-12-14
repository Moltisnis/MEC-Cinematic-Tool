#pragma once
#include <Windows.h>
#include <stdarg.h>

// Playthrough log (testing only, 2026-11-23): [Debug] PlaythroughLog = true in Cinematic Tools\config.ini. Not in the
// menu and off by default; while it's off nothing here is made or done (no thread, no rings, no listener, no file),
// and every call site costs one test of a plain bool (the inline wrappers below test g_On before any out-of-line call).
//
// One line of JSON per event (.jsonl), for a whole playthrough: missions, story messages, the world's streaming,
// characters, voice lines, Faith, the tools' own CT.log lines (every one: the ct mirror) and the session itself. Into
// "Cinematic Tools\Playthrough\PT_<YYYY-MM-DD_HH-MM-SS>_<pid>.jsonl" (beside CT.log), with <name>.summary.txt and
// index.jsonl beside it. The design: Playthrough_2026-11-23 (the design text and its two reviews).
//
// How it works:
// - Producers (hooks, the game's threads, the tools' threads) copy what they report into a record on their own stack
//   (every game read under __try there), then claim a slot of one of two lock-free rings (main 8192 x 512 B, priority
//   512 x 512 B), copy the record in and publish it. A full ring drops the line and counts it; nothing ever waits.
// - Memory: one block made in Init while on (the rings, the writer's 1 MB buffer and its tables: about 6.4 MB,
//   sizeof(Big) in PlaythroughLog.cpp), committed up front, fixed; nothing grows with the session.
// - One writer thread (its own name, below normal; raised to normal while a ring fills or a loading screen is up)
//   drains both rings every 100 ms, sorts the lines by time, keeps the state each line carries (level, running
//   mission, the L/P/D/R/C flags), formats them with no C runtime and no heap, and writes them with one WriteFile.
// - The writer never calls game code, never takes a lock a game thread takes, never logs to CT.log (its CT.log lines
//   go through a one-line mailbox printed on the render thread: StampPresent) and reads the game only through the
//   tools' lock-free any-thread reads, and only after the first Present (the game's code is still encrypted before).
//
// Every function here is C-style (no allocation, no C++ objects with destructors at the call sites), so it can be
// called from functions that use __try.
namespace playlog
{
  // ---------------------------------------------------------------------------------------------------------------
  // Kinds. Each line's "k". "prio": the priority ring (written even in lifeline mode). "flush": a flush point (the
  // writer writes what it holds and rewrites the summary). "writer": made by the writer itself, never noted.
  // Note(kind, a, b, c, d, s1, s2) names a..s2 by the kind (in brackets below; a key with no name isn't written).
  // NoteFields' records carry their own keys; the keys the writer reads itself are named "(read: ...)".
  // ---------------------------------------------------------------------------------------------------------------
  enum Kind : int
  {
    K_None = 0,
    // Missions and story
    K_MissionSeen,      // [a entity, b index, c sublevel, d presublevel, s1 name] (read: entity, name) first sight
    K_MissionState,     // [a entity, b running, c step, s1 before, s2 after] (read: entity, running): its 24 state bytes
                        // changed; the writer makes mission.start / mission.stop from running
    K_MissionGone,      // [a entity] (read: entity) a mission gone (ReplayAssetLog hMissionDtor, or the poll's diff)
    K_MissionOver,      // prio, flush [a entity, b completed, c aborted] (Hooks.cpp hMissionStreamOut)
    K_MissionAbort,     // prio, flush [a entity] (ReplayAssetLog hMissionAbort)
    K_MissionWorld,     // [a entity, b in, c which: 0 SubLevel / 1 PreMissionSubLevel]
    K_MissionStart,     // writer, prio, flush
    K_MissionStop,      // writer, prio, flush
    K_Checkpoint,       // [a transform's address] fields: checkpoint.set
    K_Msg,              // a game message (PushMsg; the listener in PlaythroughSources.cpp)
    // World and streaming
    K_LevelLoad,        // prio, flush [a world, b level, c data, s1 name, s2 alt_name] (read: name)
    K_LevelUnload,      // prio, flush [a world, b level, s1 name]
    K_LoadScreenShow,   // writer, prio, flush (polled: util::hooks::LoadScreenShown)
    K_LoadScreenHide,   // writer, prio
    K_SubLevelEvent,    // [a entity, b event, c from_mission, d caller_rva, s1 bundle, s2 phase_before]
    K_SubLevelGone,     // [a entity, s1 bundle]
    K_SubLevelUnload,   // fields (SubLevelUnload): id, container, container_class, from_streaming_update, caller_rva;
                        // asked again within 2 s (a sub-level kept: "not done" each tick): a repeat (counted)
    K_Bundle,           // [a what: 0 register / 1 load / 2 unload, b compartment, c parent, d kind, s1 name]; written
                        // as bundle.register / bundle.load / bundle.unload (Bundle)
    K_Pause,            // writer, prio (polled: gamestate::Paused)
    K_Loading,          // writer, prio (polled: gamestate::Loading {loading}; and MsgLoading's start {msgs: true, why}
                        // and end {msgs: false, seconds, end})
    // Characters, AI and combat
    K_SpawnerMade,      // [a entity, b data, c max, d team, s1 template, s2 template2] (read: entity)
    K_SpawnerGone,      // [a entity] (read: entity); the writer adds "made" (the t of its spawner.made)
    K_CharGone,         // fields (CharGone): entity, vtable_rva, class, going, place (read: entity)
    K_ClientCharGone,   // fields (CharGone): entity, vtable_rva, class (no place: the server entities' read only)
    K_DroneGone,        // fields (CharGone): as char.gone
    K_VehicleGone,      // fields (CharGone): as char.gone
    K_DestroyRequest,   // fields (DestroyRequest): as char.gone, then owner, owner_class, caller_rva
    K_BodyDead,         // [a body]
    K_FaithDamage,      // [a component, b info] (fields from Damage)
    K_FaithDamageRaw,   // NoteRaw [a component, b info]: the info's and the result's first bytes
    K_AlertLevel,       // writer, prio (not written in this build: its poll is left out)
    // Audio and dialog
    K_VoiceLine,        // fields (VoiceLine): node, wave, language, queued, slot, stream
    K_VoiceStart,       // [a node, b slot] (VoiceStart; read: node, slot)
    K_VoiceEnd,         // [a node, b slot] (read: node, slot); the writer adds "seconds" since its voice.start
    // Faith
    K_FaithPos,         // [a soldier] (fields from GameFrame, 1 Hz)
    K_FaithJump,        // [a soldier] (fields)
    K_FaithSoldier,     // prio [a from, b to, s1 why] (read: to; 0 sets the "D" state flag)
    K_FaithHealth,      // [a health x 1000]
    // The tools and the session
    K_Ct,               // a CT.log line (MirrorCt), whole up to 4096 characters: a longer one than CtMost comes in
                        // parts {part, parts, id}; lines starting "Exit:" are flush points
    K_Crash,            // prio, flush: a [CRASH] line (CrashLine), cut in parts of up to 443 characters
    K_FrameHitch,       // [a ms x 1000, b loading, c load_msgs] (FrameTime; none while the game's loading flag is up,
                        // so "loading" is the messages' loading state: MsgLoading)
    K_FrameGap,         // [a ms x 1000, b loading (the game's flag or MsgLoading), c paused, d load_msgs] (FrameTime)
    K_FrameStats,       // writer (60 s, from StampPresent's histogram)
    K_FrameStall,       // writer: Present, the camera hook or the server tick stopped for 2 s (not while the game's
                        // loading flag or a loading screen is up, not paused; inside the messages' loading state it is
                        // written, with load_msgs); with game_frames: the camera hook's frames since that beat (a
                        // hidden window's Present stops while the game's frames go on; a frozen game's stop too)
    K_FrameResume,      // writer: it came back (game_frames: the camera hook's frames over the stop)
    K_Tools,            // writer: free camera, replay busy, the tools' rain / snow; on change
    K_UserMark,         // prio, flush [a number] (DrawStatus' button)
    K_Config,           // prio [s1 line ("+" new / "-" gone), s2 section] (ConfigSaved)
    K_Sources,          // prio [s1 text] which sources are live (fields; from FrameTime at the first Present and 60 s)
    K_Listener,         // prio [a manager, b handle, c categories, d result] (fields)
    K_QuitStarted,      // prio, flush [a quit_state, b ticket] (Main.cpp HangWatch)
    K_ExitHangKill,     // prio, flush (Main.cpp HangWatch, before its ExitProcess(42))
    K_ExitStop,         // writer, prio, flush (Stop)
    K_ExitProcess,      // writer (OnProcessExit)
    K_SessionHeader,    // writer: the first line of every part
    K_SessionStats,     // writer, 60 s
    K_SessionClock,     // writer, 10 min: the wall clock read again
    K_SessionSummary,   // writer: totals (Stop, OnProcessExit)
    K_Repeat,           // writer: lines left out as repeats {of, key, n, first, last}
    K_Thread,           // writer: a thread's id and its roles
    K_LogNote,          // writer: the log's own notes (lifeline, disk, parts, lost lines)
    K_Info,             // [s1 text] any other note (fields)
    K_Count
  };

  // The message managers a listener is on
  enum Manager : int { M_Client = 0, M_Server = 1, M_Core = 2, M_Count = 3 };

  // Message type indexes (MsgRecord::TypeIndex, CountMsg): a type's row in PlaythroughMessages.inc, its PTM_MESSAGE
  // rows in file order (0 .. PTM_MESSAGE_COUNT - 1), then its PTM_EXTRA rows (PTM_MESSAGE_COUNT + their order); -1:
  // in neither. The writer names types and categories, and decodes payloads, from that table by the type id and the
  // category id themselves (its PTM_DECODER / PTM_FIELD / PTM_ENUM rows; flag names from story_reads), so a record
  // needs no names.

  // Message outcomes counted per type and manager (CountMsg). O_Gated is every message a gate cut; the listener counts
  // O_GatedType (its (type, manager) gate: 10 a second, CAP1 1) or O_GatedAll (its manager's gate: 300 a second), and
  // CountMsg adds each of those to O_Gated as well.
  enum MsgOutcome : int { O_Seen = 0, O_Kept, O_Gated, O_Denied, O_Full, O_GatedType, O_GatedAll, O_Count };

  // Thread roles (a thread can have several: the server update can run on the main loop's thread or a job's)
  enum Role : unsigned { R_Game = 1, R_Server = 2, R_Render = 4, R_Writer = 8, R_Tools = 16 };

  // Sizes
  const int TextMost = 120;          // a Note string's bytes
  const int RawMost = 0x128;         // NoteRaw's bytes (faith.damage: 0x100 of the info + 0x24 of the result fit)
  const int CtMost = 443;            // a CT.log line part's characters (and a [CRASH] line part's)
  const int MsgTypesMost = 2048;     // message type indexes (the generated table's; -1: not in it)
  const int MsgPayloadMost = 0xA0;   // a message's bytes copied from + 0x30
  const int MsgTextMost = 48;        // a message string's bytes
  const int MsgTexts = 3, MsgObjs = 2, MsgObjMost = 40;
  const int PersonaMost = 128;       // a persona name's bytes kept for its mask (memory only: AddPersona)

  // ---------------------------------------------------------------------------------------------------------------
  // The switch
  // ---------------------------------------------------------------------------------------------------------------
  // Set once in Init, before any hook or tools thread exists (as util::g_DiagnosticsOn), and last there: only when
  // the rings, the wake event and the writer all exist.
  extern bool g_On;
  inline bool On() { return g_On; }
  inline bool IsOn() { return g_On; }

  // From Main::Initialize, right after quick_start::Init (the RunCT thread; the log is open, no hook exists yet): on or
  // off for this game start. On: the rings (VirtualAlloc, top down: MinHook's room near the exe stays free), the
  // folder's full path, the config.ini text, the writer; then one CT.log line "Playthrough log: on, session <id>".
  // No game reads (the game's code isn't decrypted yet).
  void Init(bool on);

  // ---------------------------------------------------------------------------------------------------------------
  // Records a producer builds on its own stack (plain data). Every game read goes into one of these first; then the
  // ring slot is claimed, the record copied in and published, with nothing that can fault in between.
  // ---------------------------------------------------------------------------------------------------------------
  // A line's "d" fields with their own keys. Keys must be string literals (the pointer is kept). Strings are copied
  // when added (a byte loop under __try, so a string that ends at an unreadable page is kept up to there). Up to
  // about 15 fields or 460 bytes of text; what doesn't fit is left out and the line says "fields_cut".
  const int FieldArea = 464;
  const int FieldEntryBytes = 24;
  struct Fields
  {
    unsigned short Count;            // fields in Area, from its start (FieldEntryBytes each)
    unsigned short TextFrom;         // the text, from Area's end down to here
    unsigned char Cut;               // a field didn't fit
    unsigned char Pad[3];
    unsigned char Area[FieldArea];
  };
  // The text bytes still free once moreFields more fields are added (negative: they don't fit)
  inline int FieldsRoom(const Fields& f, int moreFields)
  {
    return (int)f.TextFrom - ((int)f.Count + moreFields) * FieldEntryBytes;
  }
  void FieldsInit(Fields& f);
  void AddInt(Fields& f, const char* key, __int64 value);
  void AddUint(Fields& f, const char* key, unsigned __int64 value);
  void AddHex(Fields& f, const char* key, unsigned __int64 value);       // "0x..."
  void AddBool(Fields& f, const char* key, bool value);
  void AddFloat(Fields& f, const char* key, double value);               // 4 decimals; NaN / infinite: null
  void AddVec3(Fields& f, const char* key, float x, float y, float z);   // [x,y,z], 2 decimals
  void AddStr(Fields& f, const char* key, const char* text, int most = TextMost);  // copied now, under __try
  void AddBytes(Fields& f, const char* key, const void* bytes, int size);  // hex text, copied now, under __try
  inline void NoteFields(int kind, const Fields& f);

  // A game message, from the listener's callback (PlaythroughSources.cpp). The payload, strings and class names are
  // copied in the callback (they can be freed after the dispatch).
  struct MsgText
  {
    unsigned short Offset;           // the message's own offset of the string's pointer
    unsigned char Len;
    unsigned char Trunc;             // 1: longer than MsgTextMost; 2: cut by a fault
    char Text[MsgTextMost];
  };
  struct MsgObj
  {
    unsigned short Offset;           // the message's own offset of the object's pointer
    unsigned char Len;
    unsigned char Pad;
    char Name[MsgObjMost];           // its class name
  };
  struct MsgRecord
  {
    unsigned TypeId;                 // the message's type id (djb2-xor of its type name)
    unsigned CategoryId;             // its category as read
    short TypeIndex;                 // its row (see "Message type indexes" above); -1: not in the table
    short CategoryIndex;             // its PTM_CATEGORY index when known, else -1 (the writer goes by CategoryId)
    unsigned char Manager;           // M_Client / M_Server / M_Core
    unsigned char Realm;
    unsigned char Decoder;           // its row's PTM_DEC_* id (the writer looks it up by TypeId first; this is
                                     // used for a type the table doesn't have), 0: none
    unsigned char Discovery;         // 1: one of its type's first 3 (strings and objects found by probing)
    unsigned char Private;           // 1: a private type (PTM_F_PRIVATE, or a PTM_C_PRIVATE category's): no String, no
                                     // raw payload; Payload holds only its PTM_KEEP bytes (the rest zero)
    unsigned char Pad[3];
    unsigned Size;                   // its size (the table's, or read)
    __int64 ManagerAddress;
    unsigned short PayloadLen;       // bytes in Payload (at most MsgPayloadMost)
    unsigned char TextCount, ObjCount;
    unsigned char Payload[MsgPayloadMost];  // the message's bytes from + 0x30
    MsgText Texts[MsgTexts];
    MsgObj Objs[MsgObjs];
  };
  inline bool PushMsg(const MsgRecord& r);
  // Counts one message of a type (index -1: not in the table) on a manager: seen, kept, gated (by which gate), denied,
  // or dropped because the ring was full (PushMsg counts that itself). Relaxed atomics; any thread.
  inline void CountMsg(int typeIndex, int manager, int outcome);

  // The loading state the game's own messages give (the 2026-11-24 run's start-up loads had no loading screen and no
  // loading flag, so their hitches counted as play): on at ClientStartSingleplayer, ServerLoadLevel, ServerUnloadLevel
  // or ClientLevelUnload, off at ClientEnteredIngame / CoreEnteredIngame, or 10 s after ClientLevelLoaded /
  // ServerLevelLoaded with no EnteredIngame, or after 120 s at most. The listener calls MsgLoad (any game thread, every
  // such message, gated or not: atomics only, at most 8 compare-exchange tries, nothing blocks); FrameTime and the
  // writer read MsgLoading (its "L" state flag, the loading lines with "msgs", hitches' "load_msgs"). frame.stall and
  // the writer's priority don't go by it, only by the game's own loading flag and loading screen (the 2026-11-29
  // review: such a period can last 120 s, and the quit's never ends).
  enum MsgLoadEvent : int
  {
    ML_StartSingleplayer = 1, ML_LoadLevel, ML_ServerUnloadLevel, ML_ClientLevelUnload,   // the starts
    ML_LevelLoaded, ML_InGame
  };
  inline void MsgLoad(int what);
  inline bool MsgLoading();

  // ---------------------------------------------------------------------------------------------------------------
  // Producers. Strings are copied at the call (at most TextMost bytes each, under __try). Every line is stamped with
  // its thread, the QPC, the main view's frame and Faith's last published place.
  // ---------------------------------------------------------------------------------------------------------------
  inline void Note(int kind, __int64 a = 0, __int64 b = 0, __int64 c = 0, __int64 d = 0, const char* s1 = nullptr,
    const char* s2 = nullptr);
  inline void NoteRaw(int kind, const void* bytes, int size, __int64 a = 0, __int64 b = 0);

  // The game-side producers (bodies: PlaythroughSources.cpp, as playlog::impl::*). The arguments are evaluated before
  // the inline test: where an argument costs a read (CameraManager's GetPlayerSoldier), the call site tests On() first.
  inline void GameFrame(const float* m4x4, __int64 soldier, bool cameraOn, bool replayBusy);
  inline void ServerTick();
  inline void FrameTime(float ms);
  inline void SubLevelEvent(__int64 entity, unsigned id, bool fromMission, __int64 ret);
  inline void SubLevelGone(__int64 entity);
  inline void SpawnerMade(__int64 entity, __int64 data);
  inline float HealthOf(__int64 component);
  inline void Damage(__int64 component, __int64 info, __int64* result, float before, float after, bool protectedHit);

  // The hooks' taps that read the game (bodies: PlaythroughSources.cpp, as playlog::impl::*). Each takes only what its
  // hook already has (the hook's own arguments and _ReturnAddress()) and makes its own reads, in C-style functions
  // with their own __try; none reads the tables Util/Hooks.cpp keeps under LockReplaySounds / LockHeard, and each call
  // site is outside every lock its hook takes (the sites: Playthrough_2026-11-23's hookups.md). One line per site.
  // - The destructors' first line (Util/Hooks.cpp hServerCharacterDtor, hClientCharacterDtor, hServerDroneDtor,
  //   hServerVehicleDtor); kind: K_CharGone, K_ClientCharGone, K_DroneGone or K_VehicleGone (another: nothing)
  inline void CharGone(__int64 entity, int kind);
  // - hDestroyRequest's first line: written for a server character, drone or vehicle only (design 1.3)
  inline void DestroyRequest(__int64 entity, __int64 owner, __int64 returnAddress);
  // - hSubLevelUnload, before its own test (every call, whatever the replay holds)
  inline void SubLevelUnload(__int64 request, __int64 returnAddress);
  // - hVoiceLineQueue after the game's queue (*slot is read in the body, under __try: review 07 item 22), hVoiceLineStart
  //   after the game's start
  inline void VoiceLine(__int64 node, __int64 wave, __int64 language, const int* slot, bool queued);
  inline void VoiceStart(__int64 node, int slot);
  // - Camera/ReplayAssetLog.cpp NoteBundle's first line (before its own "not recording" return): bundle.register /
  //   load / unload, the name given (register) or the compartment table's (load, unload)
  inline void Bundle(int what, unsigned compartment, unsigned parent, int kind, const char* name);
  // - hHumanDamage: the game's own call made through DamageThrough (Faith's health read before and after it; off: the
  //   call alone, as today), and DamageProtected in the replay's protect branch, before its return
  typedef __int64*(__fastcall* tHumanDamageCall)(__int64 component, __int64* result, __int64 info);
  inline __int64* DamageThrough(tHumanDamageCall original, __int64 component, __int64* result, __int64 info);
  inline void DamageProtected(__int64 component, __int64 info, __int64* result);
  // - Main.cpp HangWatch: the quit started (quit.started, a flush point), and right before its ExitProcess(42)
  //   (exit.hangkill, then a flush point waited on for up to ms)
  inline void QuitStarted(__int64 quitState, __int64 ticket);
  inline void HangKill(DWORD ms);

  // Every CT.log line (Util/Log.cpp's PrintMessage and TryWarning, after their IsDiagnosticLine tests): its own
  // va_copy and vsnprintf (plain, as Log.cpp's) into a 4 KB stack buffer, the profile folder masked there (MaskProfile),
  // then into the ring in parts of CtMost characters (so long lines, "Progression (read only)" with its flags, are kept
  // whole). Lock-free; the writer's own thread is skipped. type: "", "[WARNING] ", "[ERROR] " or "[OK] ".
  inline void MirrorCt(const char* type, const char* format, va_list args);

  // ---------------------------------------------------------------------------------------------------------------
  // Control
  // ---------------------------------------------------------------------------------------------------------------
  // Wakes the writer now (a flush point noted, the quit started)
  inline void Urgent();
  // A [CRASH] line into the priority ring, in parts, with no large stack buffer and no lock (Util/Log.cpp's
  // log::CrashNote: so every [CRASH] line is kept), masked as MaskProfile masks (read from the text, each part written
  // straight into its slot: no buffer; the third privacy round's nit c). Queue only.
  inline void CrashLine(const char* text);
  // After a crash's lines (the end of Main.cpp's CrashFilter and NoteRuntimeEnd): wakes the writer and waits up to ms
  // for it to have written them; if it doesn't (stuck, dead, or the crash is on it), writes them itself when it can
  // take the consumer token (no second consumer while the writer drains). If the writer still holds the token after
  // the wait, nothing is written here (an accepted change from review 07 item 9, which had the crash path write its
  // own lines then: see CrashFlush in PlaythroughLog.cpp). No FlushFileBuffers. The log goes on after (the game goes on
  // after an ImGui box's Ignore).
  inline void CrashFlush(DWORD ms);
  // CrashLine + CrashFlush(300): for a caller that has one line only (not used with CrashLine in log::CrashNote:
  // that would keep the line twice)
  inline void CrashNote(const char* text);
  // A flush point now: waits up to ms for the writer to have written everything noted before (HangWatch: before its
  // ExitProcess(42))
  inline void Flush(DWORD ms);
  // Main::Run's exit: exit.stop, a flush point, the summary, and a CT.log line with the totals (on the caller's
  // thread). The writer keeps running (the game's own closing still sends messages; OnProcessExit ends the file).
  inline void Stop(DWORD ms);
  // DllMain's process detach: every other thread is gone. No locks, no C runtime, no heap, no new file: what the
  // writer held (its buffer and the rings) is written, then exit.process, session.summary, the summary file and the
  // index's "end" line, and the files are closed.
  inline void OnProcessExit();
  // Main::SaveConfig, after the file is written: the config.ini lines that changed (config lines)
  inline void ConfigSaved();
  // UI::DrawMiscMenu, after perf::DrawUI(): one line of text and the "Mark this moment" button (ImGui::Text and
  // ImGui::Button only, no Push / Pop). Drawn only while on.
  inline void DrawStatus();

  // ---------------------------------------------------------------------------------------------------------------
  // For PlaythroughSources.cpp's producers (implemented in PlaythroughLog.cpp)
  // ---------------------------------------------------------------------------------------------------------------
  // GameFrame (the camera hook's thread, the main view only), first: the frame count, Faith's place for every line's
  // "p" (place3: x, y, z; nullptr when she's gone), the camera hook's heartbeat, the "game" role.
  inline void StampGameFrame(const float* place3);
  // ServerTick, first: the server tick's heartbeat and the "server" role
  inline void StampServer();
  // FrameTime (the render thread, every Present it sees), first: the first one opens the file (the writer does that);
  // Present's heartbeat, the "render" role, the frame-time histogram for frame.stats, and the writer's CT.log
  // mailbox printed here (util::log::Write)
  inline void StampPresent(float ms);
  // The tools' own state for the "tools" line and the R / C flags: GameFrame every frame (two relaxed stores), the
  // weather from FrameTime once a second (weather::GetRainyLook / GetSnow take weather's mutex: never on the writer)
  inline void SetTools(bool cameraOn, bool replayBusy);
  inline void SetWeather(bool rainOn, bool snowy, float snowAmount);
  // True after the first StampPresent (game reads and code checks only from then on)
  bool Presented();
  // The main view's frame count (StampGameFrame's)
  unsigned Frame();

  // ---------------------------------------------------------------------------------------------------------------
  // The out-of-line bodies (call the inline wrappers above, not these)
  // ---------------------------------------------------------------------------------------------------------------
  namespace impl
  {
    // PlaythroughLog.cpp
    void Note(int kind, __int64 a, __int64 b, __int64 c, __int64 d, const char* s1, const char* s2);
    void NoteRaw(int kind, const void* bytes, int size, __int64 a, __int64 b);
    void NoteFields(int kind, const Fields& f);
    bool PushMsg(const MsgRecord& r);
    void CountMsg(int typeIndex, int manager, int outcome);
    void MsgLoad(int what);
    bool MsgLoading();
    void MirrorCt(const char* type, const char* format, va_list args);
    void Urgent();
    void CrashLine(const char* text);
    void CrashFlush(DWORD ms);
    void Flush(DWORD ms);
    void Stop(DWORD ms);
    void OnProcessExit();
    void ConfigSaved();
    void DrawStatus();
    void StampGameFrame(const float* place3);
    void StampServer();
    void StampPresent(float ms);
    void SetTools(bool cameraOn, bool replayBusy);
    void SetWeather(bool rainOn, bool snowy, float snowAmount);
    // The masks (the privacy reviews of 2026-11-29 and their third round), in place: the Windows account's folder
    // (%USERPROFILE%, read once in Init; any case, %XX decoded, a separator as a run of '\', '/', %5C, %2F, %255C or
    // \u005c, a cut one at the text's end too) as "%USERPROFILE%"; its known folders outside it (Documents, Pictures,
    // Videos, Music, Desktop, Downloads) as "%DOCUMENTS%" ...; any "\Users\<name>" (and, for a profile outside \Users\,
    // the segment after its parent folder) as "<user>" (the name up to a separator, a byte no file name holds but '?',
    // ',' or ';'); the account's names (its folder's, the Windows user name, the 8.3 name) as a path segment and as a
    // word (a short one before a path's mark only), as "<user>"; a persona name AddPersona was given as "<persona>".
    // text holds len bytes in a buffer of cap; returns the new length (at most cap) and sets *cut when its end had to
    // be cut to fit.
    // endCut: the text's end is a cut (its producer stopped it there: MsgTextMost, CtLineMost, a fault), so a persona
    // or a name as a word cut by it is masked too (the fourth privacy round's items 1 and 4). Plain loops over tables
    // made in Init (the persona slots: atomics): no lock, no C runtime but memmove, no heap; any thread (the listener's
    // Strings, MirrorCt, the header's names, the config text, the writer's texts).
    int MaskProfile(char* text, int len, int cap, bool* cut, bool endCut = false);
    // A persona name, from a private message's String (PlaythroughSources.cpp's listener: the PTM_PERSONA rows; any
    // game thread): kept in a fixed slot in memory only, never written; MaskProfile masks it from then on. Atomics and
    // byte loops only, nothing blocks. At most PersonaMost bytes (a longer one: its first PersonaMost, counted cut);
    // control bytes at its end left off, one with a control byte in it, one of fewer than 3, or with no slot left (16),
    // only counted (session.summary's masks).
    void AddPersona(const char* text, int len);
    // PlaythroughSources.cpp
    void GameFrame(const float* m4x4, __int64 soldier, bool cameraOn, bool replayBusy);
    void ServerTick();
    void FrameTime(float ms);
    void SubLevelEvent(__int64 entity, unsigned id, bool fromMission, __int64 ret);
    void SubLevelGone(__int64 entity);
    void SpawnerMade(__int64 entity, __int64 data);
    float HealthOf(__int64 component);
    void Damage(__int64 component, __int64 info, __int64* result, float before, float after, bool protectedHit);
    void CharGone(__int64 entity, int kind);
    void DestroyRequest(__int64 entity, __int64 owner, __int64 returnAddress);
    void SubLevelUnload(__int64 request, __int64 returnAddress);
    void VoiceLine(__int64 node, __int64 wave, __int64 language, const int* slot, bool queued);
    void VoiceStart(__int64 node, int slot);
    void Bundle(int what, unsigned compartment, unsigned parent, int kind, const char* name);
    __int64* DamageThrough(tHumanDamageCall original, __int64 component, __int64* result, __int64 info);
    void DamageProtected(__int64 component, __int64 info, __int64* result);
  }

  inline void Note(int kind, __int64 a, __int64 b, __int64 c, __int64 d, const char* s1, const char* s2)
  {
    if (g_On) impl::Note(kind, a, b, c, d, s1, s2);
  }
  inline void NoteRaw(int kind, const void* bytes, int size, __int64 a, __int64 b)
  {
    if (g_On) impl::NoteRaw(kind, bytes, size, a, b);
  }
  inline void NoteFields(int kind, const Fields& f) { if (g_On) impl::NoteFields(kind, f); }
  inline bool PushMsg(const MsgRecord& r) { return g_On && impl::PushMsg(r); }
  inline void CountMsg(int typeIndex, int manager, int outcome) { if (g_On) impl::CountMsg(typeIndex, manager, outcome); }
  inline void MsgLoad(int what) { if (g_On) impl::MsgLoad(what); }
  inline bool MsgLoading() { return g_On && impl::MsgLoading(); }
  inline void GameFrame(const float* m4x4, __int64 soldier, bool cameraOn, bool replayBusy)
  {
    if (g_On) impl::GameFrame(m4x4, soldier, cameraOn, replayBusy);
  }
  inline void ServerTick() { if (g_On) impl::ServerTick(); }
  inline void FrameTime(float ms) { if (g_On) impl::FrameTime(ms); }
  inline void SubLevelEvent(__int64 entity, unsigned id, bool fromMission, __int64 ret)
  {
    if (g_On) impl::SubLevelEvent(entity, id, fromMission, ret);
  }
  inline void SubLevelGone(__int64 entity) { if (g_On) impl::SubLevelGone(entity); }
  inline void SpawnerMade(__int64 entity, __int64 data) { if (g_On) impl::SpawnerMade(entity, data); }
  inline float HealthOf(__int64 component) { return g_On ? impl::HealthOf(component) : 0.f; }
  inline void Damage(__int64 component, __int64 info, __int64* result, float before, float after, bool protectedHit)
  {
    if (g_On) impl::Damage(component, info, result, before, after, protectedHit);
  }
  inline void CharGone(__int64 entity, int kind) { if (g_On) impl::CharGone(entity, kind); }
  inline void DestroyRequest(__int64 entity, __int64 owner, __int64 returnAddress)
  {
    if (g_On) impl::DestroyRequest(entity, owner, returnAddress);
  }
  inline void SubLevelUnload(__int64 request, __int64 returnAddress) { if (g_On) impl::SubLevelUnload(request, returnAddress); }
  inline void VoiceLine(__int64 node, __int64 wave, __int64 language, const int* slot, bool queued)
  {
    if (g_On) impl::VoiceLine(node, wave, language, slot, queued);
  }
  inline void VoiceStart(__int64 node, int slot) { if (g_On) impl::VoiceStart(node, slot); }
  inline void Bundle(int what, unsigned compartment, unsigned parent, int kind, const char* name)
  {
    if (g_On) impl::Bundle(what, compartment, parent, kind, name);
  }
  inline __int64* DamageThrough(tHumanDamageCall original, __int64 component, __int64* result, __int64 info)
  {
    return g_On ? impl::DamageThrough(original, component, result, info) : original(component, result, info);
  }
  inline void DamageProtected(__int64 component, __int64 info, __int64* result)
  {
    if (g_On) impl::DamageProtected(component, info, result);
  }
  inline void QuitStarted(__int64 quitState, __int64 ticket)
  {
    if (g_On) { impl::Note(K_QuitStarted, quitState, ticket, 0, 0, nullptr, nullptr); impl::Urgent(); }
  }
  inline void HangKill(DWORD ms) { if (g_On) { impl::Note(K_ExitHangKill, 0, 0, 0, 0, nullptr, nullptr); impl::Flush(ms); } }
  inline void MirrorCt(const char* type, const char* format, va_list args) { if (g_On) impl::MirrorCt(type, format, args); }
  inline void Urgent() { if (g_On) impl::Urgent(); }
  inline void CrashLine(const char* text) { if (g_On) impl::CrashLine(text); }
  inline void CrashFlush(DWORD ms) { if (g_On) impl::CrashFlush(ms); }
  inline void CrashNote(const char* text) { if (g_On) { impl::CrashLine(text); impl::CrashFlush(300); } }
  inline void Flush(DWORD ms) { if (g_On) impl::Flush(ms); }
  inline void Stop(DWORD ms) { if (g_On) impl::Stop(ms); }
  inline void OnProcessExit() { if (g_On) impl::OnProcessExit(); }
  inline void ConfigSaved() { if (g_On) impl::ConfigSaved(); }
  inline void DrawStatus() { if (g_On) impl::DrawStatus(); }
  inline void StampGameFrame(const float* place3) { if (g_On) impl::StampGameFrame(place3); }
  inline void StampServer() { if (g_On) impl::StampServer(); }
  inline void StampPresent(float ms) { if (g_On) impl::StampPresent(ms); }
  inline void SetTools(bool cameraOn, bool replayBusy) { if (g_On) impl::SetTools(cameraOn, replayBusy); }
  inline void SetWeather(bool rainOn, bool snowy, float snowAmount) { if (g_On) impl::SetWeather(rainOn, snowy, snowAmount); }

#ifdef PLAYLOG_HARNESS
  // The offline harness only: the folder (instead of ".\Cinematic Tools\Playthrough") and smaller caps
  namespace impl
  {
    void HarnessSetup(const wchar_t* folder, unsigned __int64 partBytes, unsigned __int64 sessionBytes,
      unsigned __int64 lifelineFreeBytes, unsigned __int64 stopFreeBytes);
    // Counters for the harness' checks: lines noted (every kind), dropped (ring full), lost (stuck slots), written
    void HarnessCounts(unsigned __int64* noted, unsigned __int64* dropped, unsigned __int64* lost,
      unsigned __int64* suppressed, unsigned __int64* lifelineSkipped, unsigned __int64* lines);
    // Shorter session.stats / session.clock intervals, and the writer thread (to suspend or kill it)
    void HarnessIntervals(unsigned statsMs, unsigned clockMs);
    HANDLE HarnessWriter();
    // The next line of this kind waits 1.5 s between its claim and its publish (a slot claimed and not published)
    void HarnessStallNext(int kind);
    // The bytes Init commits (sizeof(Big)), for the memory figure
    unsigned __int64 HarnessBigBytes();
    // MsgLoading's two ends that go by time (10 s after a level loaded, 120 s at most), shorter
    void HarnessMsgLoadTimes(unsigned afterLevelMs, unsigned mostMs);
    // The header's location class of a module's full path ("game", "program_files", "program_data", "profile",
    // "other"), as the modules list writes it
    const char* HarnessModuleClass(const wchar_t* path);
    // MaskProfile's tables made from another profile folder, Windows user name and 8.3 name (made-up ones, for its
    // cases; user and shortLeaf may be nullptr); a profile of nullptr: the real ones again
    void HarnessMaskProfileAs(const wchar_t* profile, const wchar_t* user = nullptr,
      const wchar_t* shortLeaf = nullptr);
    // The known folders the masks are made from: 6 (Documents, Pictures, Videos, Music, Desktop, Downloads; nullptr
    // none), made-up ones for the mask cases; nullptr: the ones Init read
    void HarnessKnownFoldersAs(const wchar_t* const* folders);
    // The DBCS lead bytes of another code page (932, say), for the mask cases; 0: the ANSI code page's again
    void HarnessDbcsAs(unsigned codePage);
    // The header's folder text (masked as Init's) for a made-up exe path and log folder; returns the folder's class
    const char* HarnessHeaderFolder(const wchar_t* exePath, const wchar_t* folder, char* out, int size);
    // A module's class with a made-up game folder
    const char* HarnessModuleClassIn(const wchar_t* path, const wchar_t* gameDir);
    // The crash path's mask (MaskStream) of text[0, len): its first cap bytes into out; returns its whole length
    // (endCut as MaskProfile's)
    int HarnessMaskStream(const char* text, int len, char* out, int cap, bool endCut = false);
  }
#endif
}
