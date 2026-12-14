#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "AnimSections.h"
#include "PoseKeys.h"

class INIReader;

// GAME > Pose: Faith, KrugerSec and other people posed bone by bone in the
// game (Research_Pose_Editor_2026-11-08.md).
//
// How: the game's own pose override, the one its Dash ghosts and the tools'
// replay use. Each pose slot of a pose manager has one override pointer (page
// + 0x30); the Ant pose job (0x142FCC7C0 -> 0x142FCF620) blends the bones it
// lists toward it by its weight, after the character's animation and IK, and
// the game then builds the world pose and the skinning matrices from that
// (antFbBuildRenderTransforms, 0x142FCFC30). A held pose lists the held root
// (Hips on people) and every bone below it, weight 1: bones 0 - 3 (where the
// character is: the client entity follows its pose's root), the camera bones
// and Connect stay the game's. Faith's box pose (soldier + 0x340, her culling
// box) gets the same bones.
//
// Only bodies the game animates take an override (its pose job doesn't run
// for the others: taken down, or far away). Whether the game takes it while
// time is frozen wasn't known when this was built: the log says, every 10 s
// while a pose is held ("Pose: ... the game took the pose in N of M frames").
//
// Steps aside (the override taken out, the pose kept) while a replay records
// or plays; never writes over another override (the replay's, a Dash
// ghost's).
namespace pose_editor
{
  // At the tools' start, on the init thread with their other hooks (Main::Init): the game's pose blend hooked
  // ahead (it only passes on until a pose is taken), so the first Take doesn't make the hook mid-frame
  void Init();

  // Why posed characters on the camera track's clock are kept at a time the Timeline window's playhead isn't at (2a.1,
  // 2a.2): where a shot sequence's later shot left them (its time counts the shots before it, which one track's ruler
  // doesn't have); where its first shot left them, another track shown; or the track shown ends before that time (a
  // shorter one picked, its end keyframes moved or deleted)
  enum TrackKept { KeptNot = 0, KeptLaterShot = 1, KeptOtherTrack = 2, KeptPastEnd = 3 };

  // Every frame from the camera hook on the main view, on the game's thread,
  // after the replay's update: Faith's soldier (0: none), whether a replay
  // records or plays, whether time is frozen (for the log), the game's time
  // scale now (0 frozen; Game speed and its own slow motion in it) and the
  // camera track's time (seconds, -1 while no track plays): the animation
  // clips' clocks. trackPreview: that time is the Timeline window's playhead
  // previewing (no track plays; the Pose window says so, and voices stay
  // silent while it moves; 2026-11-30). trackKept: the Timeline window keeps
  // them at that time, not at its playhead, until it moves (TrackKept: why;
  // 2a.1, 2a.2). trackPaused: that time is a paused track's (it moves only
  // when set: the Timeline window's playhead or the CAMERA tab's track
  // slider by hand, Time-lapse a frame at a time; not a play)
  void Update(__int64 soldier, bool replayBusy, bool timeFrozen, float gameTimeScale, double trackTime,
    bool trackPreview = false, int trackKept = KeptNot, bool trackPaused = false);

  // From the camera hook for every render view, after the free camera is
  // written: the main view, for the bones' dots (only while the menu is open)
  void OnViewWritten();

  // GAME > Pose (inside the GAME tab, at Present)
  void DrawUI();

  // The Pose window, at Present after the Hotkeys window (its own g_Mutex lock)
  void DrawWindow();
  // The Pose window opened in front with its Spawn tab open and in view (the Timeline's
  // "+ Add > Character"; its own g_Mutex lock). False: posing isn't available (the window says why)
  bool ShowSpawnList();

  // The Pose window's hotkeys (keyframes, Undo / Redo), from the input's thread right after it read the keys
  // (InputSystem::HotkeyUpdate, with the game's window in front); only while the tools' menu and the Pose window
  // are open (its own g_Mutex lock)
  void HotkeyUpdate();

  // Main's config, the [Pose] section
  void ReadConfig(INIReader* pReader);
  std::string GetConfig();

  // The held pose's bones and turning rings over the picture, with the menu
  // open (before the lights' dots: a click on a bone is the pose's)
  void DrawOverlay();

  // Right after ImGui's NewFrame, before any overlay (2026-11-16): a press that
  // came as the Pose window's file window closed (a double-click on a file in
  // it) is taken off ImGui's input until the buttons are up
  void QuietMouse();

  // A row's most sections (2c.1)
  const size_t AnimMaxSections = 64;

  // A section of a posed character's Animation row (2026-12-01, Sequencer 2c.1; PoseAnimTrack.inl): a clip at a
  // track time, as UE5's Animation track's (anim_sections::Section: its time, trims, play rate, weight and eases)
  struct AnimSpec
  {
    unsigned Id = 0;                      // the section's, on its row (0: a new one, playing CopyOf's clip)
    unsigned CopyOf = 0;                  // a new section (Id 0): the section whose clip it plays (a split's second
                                          // part)
    anim_sections::Section S;
    int Hips = 0;                         // 0: stay in place, 1: follow the clip's travel (as the Pose window's Hips)
    float Match[2] = { 0.f, 0.f };        // older builds' hips moved across the ground (x, z; metres): read and written
                                          // for them, not used (each section starts where the one before left her)
    // The row's (SetAnimSections leaves these be)
    std::string Name;                     // its clip's
    double ClipLength = 0.0;              // its clip's length (clip s)
    bool FromGame = false;                // one of the game's own clips (the Game animations tab)
    bool Usable = true;                   // its clip fits this skeleton (else Why, and it plays as nothing)
    std::string Why;
    bool Reading = false;                 // its clip waiting to be read (loaded, or read again; Why says how far)
    bool HasClip = true;                  // false: loaded without its clip (reading, or it couldn't be read: Why)
  };

  // A Voices row's most sections, a section's shortest, and how long one not read yet is shown (s)
  const size_t VoiceMaxSections = 64;
  const double VoiceMinLength = 0.05;
  const double VoiceUnreadLength = 2.0;

  // A section of a posed character's Voices row (PoseVoiceTrack.inl): a sound file of Cinematic
  // Tools\Voices on the camera track's clock, with the Pose window's Voice tab settings
  struct VoiceSpec
  {
    unsigned Id = 0;                      // the section's, on its row
    double Start = 0.0;                   // where it begins (track s)
    double In = 0.0;                      // where in the sound it begins (s: its start trimmed off)
    double Length = 0.0;                  // how long it plays (s; at most the sound's length less In)
    bool Heard = true;                    // its sound played (off: only the face moves)
    float Volume = 1.f;
    float Jaw = 1.f, Lips = 0.5f, Closure = 1.f, Smoothing = 1.f, Lead = 0.03f;
    bool Life = true;                     // a living face
    float Blinks = 1.f, Brows = 1.f, Head = 1.f, Eyes = 1.f, LookAway = 1.f;
    bool HoldGaze = true;
    int Take = 1;
    int Feel = -1;                        // the feeling picked: -1 none, else VoiceKinds::Feelings' index
    float FeelStrength = 1.f, FeelFollow = 0.3f, FeelComes = 1.f, FeelUneven = 0.f;
    bool FeelLeftStronger = false;
    bool FeelAuto = false;                // From the voice
    float FeelSure = 0.55f;
    // The row's (SetVoiceSections leaves these be)
    std::string File;                     // its file's name in Cinematic Tools\Voices
    double SoundLength = 0.0;             // its sound's length (s; 0: not read yet)
    bool Reading = false;                 // its file being read, or waiting its turn
    std::string Why;                      // no sound and not reading: why
    bool Live = false;                    // the one playing now (in the Pose window's Voice tab)
    bool HasFace = true;                  // its character has a face a feeling can be laid on
  };

  // The Voice tab's lists and limits as the Voices row's Properties take them
  struct VoiceKinds
  {
    std::vector<std::string> Feelings;    // (none not in it)
    float SureLeast = 0.f, SureMost = 1.f, MaxLead = 0.f;
  };

  // The Timeline window's rows (TimelineWindow.cpp; 2026-11-30): what of the held poses runs on the camera track's
  // clock, in the track's time (seconds; Start can be below 0)
  struct TimelineRow
  {
    enum Kind { Keys, Clip, Voice, Animation, VoiceSections };
    int What = Keys;
    int HeldId = 0;
    std::string Name;
    bool On = true;                       // it follows the track now (the keys play / the clip plays / the voice
                                          // is on, on keys that play / the Animation row is on)
    double Start = 0.0, Length = 0.0;     // where a run of it begins and how long it is (track s)
    double Period = 0.0;                  // > 0: it loops: a run every Period, before that one and after (track s)
    std::vector<double> KeyTimes;         // Keys: the keyframes' times in that run, every bone's merged (track s;
                                          // at most 4000)
    bool ByKeys = false;                  // Voice: on its keyframes' time (else on the track's; 2a.1)
    int Clock = pose_keys::Clock_Track;   // Keys: their clock; another: shown from the track's 0 s, not following it
    bool ByClip = false;                  // Keys: on their clip's clock, the clip on the track's: following it
    // Animation (2c.1): every posed character has one: its sections in the row's order (Start and Length: from the
    // first's start to the last's end; none: 0), its Undo's and Redo's newest steps (serials; 0: none), and a number
    // that changes with each change of its sections
    std::vector<AnimSpec> Sections;
    unsigned UndoTop = 0, RedoTop = 0;
    unsigned Revision = 0;
    std::string Reading;                  // a clip being read for it ("": none)
    // Animation: its Undo's / Redo's newest step is one of its Voices row's (they share the Animation row's Undo)
    bool UndoTopVoices = false, RedoTopVoices = false;
    // VoiceSections: a posed character's Voices row, when it has a section (Start and Length: from the earliest
    // start to the latest end), its sections in start order; Revision: its own
    std::vector<VoiceSpec> Voices;
  };
  // The render thread (the Timeline window), outside the camera manager's lock: it takes the pose's own (g_Mutex).
  // False when GAME > Pose isn't available.
  bool TimelineRows(std::vector<TimelineRow>& rows);
  // A posed character's keyframes put on the camera track's clock (Speed 1, Start 0, playing), as the Pose window's
  // Clock does (the render thread, outside the camera manager's lock). False: no such posed character, or no keyframes
  bool KeysToTrack(int heldId);

  // ---- The Animation rows' edits (2c.1; PoseAnimTrack.inl). The render thread (the Timeline window), outside the
  // camera manager's lock: each takes the pose's own (g_Mutex). heldId: the row's TimelineRow::HeldId. False: no such
  // posed character (or GAME > Pose isn't available, or the row changed), nothing done.

  // Its sections replaced by these, in this order: each kept by its Id (its clip and fit stay), the ones missing
  // deleted, a new one (Id 0) playing CopyOf's clip; every number made one a section can take (anim_sections::
  // Sanitize). revision: the row's Revision the sections were read from (0: any; another: false, nothing done), then
  // the row's after. undo: a step of the row's Undo first (its serial in *serial; else 0).
  bool SetAnimSections(int heldId, unsigned& revision, std::vector<AnimSpec> const& sections, bool undo,
    unsigned* serial);
  // Undo (redo: Redo) of its row's newest step, only when that step's serial is serial
  bool AnimUndo(int heldId, unsigned serial, bool redo);
  // A drag taken back (a right click during it): its row's newest step, when its serial is serial and the row is still
  // at revision, put back and gone (nothing to redo)
  bool AnimDropStep(int heldId, unsigned serial, unsigned revision);
  // The row on or off (off: the pose as with no section; its sections stay)
  bool SetAnimRowOn(int heldId, bool on);
  // What its "+" can add: the clips already read on posed characters (their rows', the Pose window's), then the
  // Animations folder's files (read when picked)
  struct AnimChoice
  {
    std::string Name, Key, Note;
    bool File = false;                    // a file to read first
    bool FromGame = false;                // one of the game's own clips (read already)
  };
  bool AnimChoices(int heldId, std::vector<AnimChoice>& out);
  // The game's own animations for its "+" (3a), as the Pose window's Game animations tab lists them: the rows whose
  // names hold every word of filter (any case), of group (0: all, else the tab's group + 1), the ones that can't play
  // on this body only with showGrey; Rows: those from first, at most count of them (Total: all that match)
  struct GameAnimChoice
  {
    std::string Name, Key, LengthText, Why;   // Key: "game:..." for AddAnimSection; Why: greyed, why
    std::string Tip;                      // its channels on this body (the tab's tooltip)
    double Length = 0.0;                  // clip s (0: a single pose)
    bool Greyed = false;
  };
  struct GameAnimPage
  {
    bool Listed = false;                  // the game's list is there (else State says how far it is)
    std::string State, Under;             // Under: how many are listed (the tab's line under its list)
    uint32_t Total = 0;
    std::vector<std::string> Groups;      // the group combo's items (all first)
    std::vector<GameAnimChoice> Rows;
  };
  bool GameAnimChoices(int heldId, std::string const& filter, int group, bool showGrey, uint32_t first,
    uint32_t count, GameAnimPage& out);
  // A section of a choice's clip at track time at, one run of it long. A file is read first (one read at a time) and
  // added when read (if its character is still posed); a game clip's key (GameAnimChoice::Key) is added at once and
  // read after (it shows reading). message: what was done, or why not; *serial: its Undo step's (a file's: the serial
  // its step gets once added).
  bool AddAnimSection(int heldId, std::string const& key, double at, std::string& message, unsigned* serial);
  // A section's clip read again after its read failed (id 0: every such section of the row). message: what was done,
  // or why not. False: none to read.
  bool AnimReadAgain(int heldId, unsigned id, std::string& message);

  // ---- The Voices rows' edits (PoseVoiceTrack.inl), as the Animation rows' (the render thread, each under the
  // pose's own lock; false: no such posed character, GAME > Pose not available, or the row changed: nothing done).
  // Their Undo steps are on the character's Animation row's Undo (AnimUndo; AnimDropStep with the Voices row's
  // revision).

  // The sound files in Cinematic Tools\Voices (read before the lock)
  bool VoiceChoices(int heldId, std::vector<std::string>& files);
  // A section of a file at track time at, the length of its sound once read (one read at a time; a file another of
  // the row's sections holds: at once). message: what was done, or why not; *serial: its Undo step's; *id: the
  // section's.
  bool AddVoiceSection(int heldId, std::string const& file, double at, std::string& message, unsigned* serial,
    unsigned* id = nullptr);
  // Its sections replaced by these (each kept by its Id: none new, the ones missing deleted), every number made one
  // a section can take; revision and undo as SetAnimSections's (the Voices row's revision)
  bool SetVoiceSections(int heldId, unsigned& revision, std::vector<VoiceSpec> const& sections, bool undo,
    unsigned* serial);
  // The row on or off (off: no section plays; the Voice tab's own voice plays as with none)
  bool SetVoiceRowOn(int heldId, bool on);
  // A section's file read again after its read failed (id 0: every such one of the row)
  bool VoiceReadAgain(int heldId, unsigned id, std::string& message);
  // The feelings and limits the Properties use (the Voice tab's)
  void VoiceKindsOf(VoiceKinds& out);

  // ---- The Timeline's one file (PoseTimelineFile.inl, each under the pose's own lock)

  // Each posed character with work of its own, as its keyframes file; quiet: unwritable sections not logged; ids: each
  // one's held id
  bool TimelineCharacters(std::vector<pose_keys::File>& out, bool quiet, std::vector<int>* ids = nullptr);
  // A file's characters put on the posed ones (said: what was done); overOwn false: one with work of its own keeps it;
  // ids: the held id each went on (0: none)
  int PutTimelineCharacters(std::vector<pose_keys::File> const& files, bool overOwn, std::string& said,
    std::vector<int>* ids = nullptr);
}
