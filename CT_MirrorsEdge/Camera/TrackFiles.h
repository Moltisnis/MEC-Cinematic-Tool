#pragma once
#include "CameraStructs.h"
#include "Looks.h"
#include "PoseKeys.h"
#include "TimelineLights.h"
#include <memory>
#include <string>
#include <vector>

// CAMERA > Camera tracks: Save, Save as, Load and the autosave (2026-11-30, the user picked "Phase 0" of
// Research_Sequencer_UX_2026-11-30.md: before, camera tracks lived in memory only and were lost when the game closed).
// Every track, the shot sequence and the Keyframe options go in one text file (.camtracks). The text and its checks are
// plain C++ (no ImGui, no game); the file window and the file's writing or reading run on a thread of their own, so a
// slow folder never holds up the game; TrackPlayer takes the answer on the menu's thread.
//
// One rule keeps a saved file loadable (the reviews, 2026-11-30): the writer and the reader bring every value through the
// same Sanitize. A value out of the ranges the tracks can play safely (a field typed past its slider with Ctrl+click,
// say) is brought into range and counted, on both sides; only a file whose text is broken (not numbers where numbers
// go, keyframes before a track, a later version's header, cut short) is refused.
namespace track_files
{
  const int MaxTracks = 1000;            // in a file, and in the tools after a load adds a file's tracks
  const int MaxKeys = 100000;            // all tracks' keyframes together, likewise
  const int MaxShots = 1000;             // the shot sequence, likewise
  const int MaxCuts = 1000;              // the Timeline's camera cuts, likewise
  const int MaxCharacters = 8;           // posed characters (the Pose window holds 8 at most)
  const int MaxNameBytes = 63;           // the Name box in a camera's Properties holds 63
  const unsigned MaxLineBytes = 65536;   // a line of a file read (a keyframe's is under 1 KB)
  const unsigned MaxFileBytes = 128u << 20;
  const int KeepAutosaves = 20;          // the autosaves of this many game runs are kept, the newest

  // The ranges a keyframe's values are brought into (Sanitize); wider than anything the menu or the drawn path makes
  const float MinGap = 0.001f;           // s between two keyframes, at least
  const float MinCutGap = 0.1f;          // s from a camera cut's start to the next one's (or the cuts' end), at least
  const float MaxTime = 1000000.f;       // s
  const float MaxPlace = 1000000.f;      // m from the world's middle: places, points gone round, curve handles
  const float MaxAngle = 1000.f;         // rad: an orbit's yaw and pitch
  const float MaxLift = 1.5707964f;      // rad: an orbit's rise (pi/2)
  const float MaxBulge = 10000.f;        // m
  const float MaxOrbitDistance = 1000000.f;

  struct Track
  {
    std::string Name;
    std::vector<CatmullRomNode> Nodes;
  };
  // A camera cut: track Track seen from Start (s) to the next cut's start (the last: to the cuts' end)
  struct Cut
  {
    float Start = 0.f;
    int Track = 0;
  };
  // TrackPlayer's Keyframe options and the rest that changes how its tracks play
  struct Options
  {
    bool LockRotation = true;
    bool LockFieldOfView = true;
    bool LockMotionBlur = true;
    bool LockTimeOfDay = false;
    bool LockShake = false;
    bool LockGameSpeed = false;
    float PlaybackSpeed = 1.f;          // 0.1 - 4
    float DefaultDuration = 3.f;        // s between new keyframes (0.05 - 3600)
    int DefaultInterpolation = Interpolation_Smooth;
    bool SequenceOnKey = false;         // the play key plays the shot sequence
  };
  struct File
  {
    std::vector<Track> Tracks;
    std::vector<int> Shots;             // the shot sequence: indices into Tracks
    int Selected = 0;                   // the track picked when saved
    bool HasOptions = false;            // read: the file had an options line
    Options Opts;
    bool CutsRow = false;               // the Timeline has a Camera cuts row (without it, no cuts)
    bool CutsOn = false;                // its tick: the Timeline plays and previews by the cuts
    std::vector<Cut> Cuts;              // in time order, each MinCutGap after the one before
    float CutsEnd = 0.f;                // the last cut's end (0 without cuts)
    bool LooksRow = false;              // the Timeline has a Looks row (without it, no looks)
    bool LooksOn = false;               // its tick: its sections change the VISUALS effects
    std::vector<looks::Section> Looks;  // its layers, the bottom one first (looks::SanitizeLooks' rules)
    std::vector<tl_lights::Light> Lights;   // the Timeline's lights (tl_lights::SanitizeLights' rules; ids 0)
    std::vector<pose_keys::File> Characters;   // posed characters' keyframes files (keys, edits, rows)
  };
  // What a write or a read changed or skipped (said in the menu's note)
  struct Notes
  {
    int ValuesFixed = 0;                // values brought into range (or a broken number put back to its default)
    int TimesMoved = 0;                 // keyframes moved later to be MinGap after the one before
    int TracksRebased = 0;              // a track whose first keyframe wasn't at 0 s: all its keyframes moved by the same
    int NamesCut = 0;                   // names longer than MaxNameBytes, cut
    int ShotsDropped = 0;               // shots naming no track, or past MaxShots
    int UnknownWords = 0;               // a later version's words in a keyframe or options line, skipped (read)
    int UnknownLines = 0;               // a later version's lines, skipped (read)
    int CutsFixed = 0;                  // camera cuts dropped (naming no track, past MaxCuts, without the row) or moved
                                        // (before 0 s, too near the one before, past MaxTime), and the end moved
    int LooksFixed = 0;                 // look sections or values dropped or brought into range (SanitizeLooks)
    int LightsFixed = 0;                // lights, keys or values dropped or brought into range (SanitizeLights)
    int CharactersLeft = 0;             // posed characters left out (unreadable or unwritable, or past MaxCharacters)
    std::string CharactersLeftWhy;      // ... named, with why
  };

  // A keyframe's fields as the version 1 file has them when they aren't written (frozen here: a later change to
  // CatmullRomNode's own defaults doesn't change what a saved file means)
  CatmullRomNode V1Defaults();
  // One keyframe brought into the ranges above (its time aside); what it changed counted in notes.ValuesFixed
  void SanitizeNode(CatmullRomNode& node, Notes& notes);
  // A whole file: every keyframe, each track's times (from 0 s, each MinGap after the one before, at most MaxTime),
  // names, shots, the selected track and the options
  void Sanitize(File& file, Notes& notes);
  // The camera cuts alone, the same rules (trackCount: the tracks they may name; row false: none kept, on false)
  void SanitizeCuts(bool& row, bool& on, std::vector<Cut>& cuts, float& end, int trackCount, Notes& notes);

  int KeyCount(File const& file);
  // Two lists of posed characters' files the same (every value bit for bit)
  bool SameCharacters(std::vector<pose_keys::File> const& a, std::vector<pose_keys::File> const& b);
  // The file's text, sanitized (the C locale's numbers, 9 digits: every float comes back exactly). False only past the
  // counts above (error says which); nothing written then.
  bool ToText(File const& file, std::string& text, Notes& notes, std::string& error);
  // A file's text read and sanitized. False with error (and the line's number) when the text is broken (see above):
  // nothing taken then. cutShort (when given): the text was cut short (empty, part of its first line, no end line or
  // other counts there, or refused on a last line with no line end), not broken otherwise.
  bool FromText(std::string const& text, File& file, Notes& notes, std::string& error, bool* cutShort = nullptr);

  // The text written into path in one step: a .tmp of this process's beside it, flushed to the disk, then it takes the
  // old file's place (MoveFileEx, a few tries); the old file stays as it was if anything fails
  bool WriteFileAtomic(std::wstring const& path, std::string const& text, std::string& error);
  bool ReadWholeFile(std::wstring const& path, std::string& text, std::string& error);

  // Cinematic Tools\Tracks as a whole path (made if it isn't there)
  std::wstring TracksFolder();
  // A path's file name alone, UTF-8: what CT.log and the menu's note say (not the user's folders)
  std::string FileNameOf(std::wstring const& path);
  // A name like the autosaves' ("autosave <...>.camtracks"): never proposed or written by Save / Save as (the
  // autosaves of old runs, "autosave <run> <date> <time>.camtracks" exactly, are deleted past KeepAutosaves)
  bool IsAutosaveName(std::wstring const& path);

  // The file window and the file's work, a thread of its own, one at a time
  enum Kind { Kind_SaveAs = 0, Kind_Save, Kind_Load };
  // Save as: the window only (its answer is the path picked: TrackPlayer then saves the tracks as they are then, with
  // Kind_Save); Load: the window, then the file read; Save: data written into path. False when one is under way
  // already, or no thread could be made (nothing started).
  bool Ask(int kind, std::wstring const& folder, std::wstring const& name, std::wstring const& path,
    std::shared_ptr<File const> data);
  int Busy();                           // -1: nothing under way; else its Kind (asked, its answer not taken yet)
  bool Answered();                      // under way and answered: waiting to be taken
  bool Working();                       // under way, its window closed (or none): the file being read or written
  struct Answer
  {
    int Kind = Kind_SaveAs;
    std::wstring Path;                  // "": the window was closed with no file (or it failed: Error)
    std::string Error;                  // "": none
    File Loaded;                        // Kind_Load, no Error: the file as read (sanitized)
    Notes Said;                         // what the write or the read changed
    int Tracks = 0, Keys = 0;           // a save: what it held
    int Characters = 0;                 // ... and its posed characters
  };
  // The answer once it's in (the menu's thread, or the game thread for saves); tracks read only when takeLoad (they
  // wait while a track plays or something is held; a load that read nothing is taken at once). False: none to take.
  bool TakeAnswer(Answer& answer, bool takeLoad);
  // A press that came as the file window closed (a double-click on a file closes it on its second press, and the game
  // comes back with the button down) isn't taken by anything until the buttons are up: UI.cpp, right after NewFrame
  void QuietMouse();

  // The autosave: data written into this game run's own file in TracksFolder() ("autosave <run> <date>
  // <time>.camtracks", named at its first write, the run one more than any there) on a thread of its own; after the
  // first, the oldest runs' are deleted while there are more than KeepAutosaves (never this run's). False: one is still
  // under way, nothing started.
  bool Autosave(std::shared_ptr<File const> data);
  // The last autosave's result, once (the game thread): false: none new; ok: whether it was written; name: its file's
  // name; error: why not
  bool TakeAutosaveResult(bool& ok, std::string& name, std::string& error);
  // What an earlier run's left .tmp became (put in its autosave's place, or kept as "(recovered)"), once: for the
  // CAMERA tab's note; loadable / unloadable: how many of them Load reads, and how many this version can't load (0.4).
  // Any thread.
  bool TakeRecovered(std::string& said, int* loadable = nullptr, int* unloadable = nullptr);

  // The offline harness only: in place of the file window, the path it would give ("": closed with no file)
  extern std::wstring (*g_WindowStub)(bool save, std::wstring const& folder, std::wstring const& name);
}
