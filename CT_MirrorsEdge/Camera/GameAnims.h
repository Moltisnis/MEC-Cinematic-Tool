#pragma once
// GAME > Pose > Game animations: the game's own clips, as GameAnimsHelper.exe read them from the game's files outside
// the game (index.bin: the list, clips.bin: the clips, in <game>\Cinematic Tools\GameAnimations; the layout is in
// GameAnimsFormat.h, the reader in GameAnimsCache.h). This module (design section 6):
//  - finds the data root the game was started with (-dataPath on its command line, else the game folder);
//  - reads the list on a thread of its own (the index loader) and checks it is the one clips.bin was written with and
//    that the game's files it was made from haven't changed (else a check run);
//  - runs GameAnimsHelper.exe (build: "Read them from the game's files"; check: by itself when the stamps or the data
//    root differ) at idle priority in a job of its own (it dies with the game, at most 256 MB), watched every 250 ms:
//    Stop, the commit floor and the 60-minute deadline end it; a guard ends it on every way out;
//  - reads one clip at a time for the Pose window (ReadClip, on pose_editor's clip thread), within a 32 MB budget.
// No game memory is read, no engine function is called. Nothing here takes pose_editor's g_Mutex: the lock order is
// pose_editor g_Mutex -> game_anims' state lock -> nothing (CT.log is written outside it). Its CT.log lines hold no
// full path (MaskPaths below).
// The UI's texts are GameAnimsTexts.h's. C++14; no Windows headers here (the .cpp uses the W API explicitly).
#include "GameAnimsCache.h"
#include "PoseGameClips.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace game_anims
{
  // A list read: index.bin checked, and clips.bin's header checked against it (its BuildId and size)
  struct Index
  {
    game_anims_cache::Index File;
    std::vector<std::string> Lower;       // per row: its anim name in lower case (ASCII letters; the filter)
    std::wstring Folder;                  // the full path of Cinematic Tools\GameAnimations (clips.bin is there)
    uint64_t BuildId = 0;                 // the list's and clips.bin's
  };

  enum class Now { None, Loading, Ready, Checking, Building, Stopped, Failed };
  // Failed: why (each its own text, GameAnimsTexts.h StateLine): Generic is U14 with Message as its %s
  enum class Why { None, Generic, Sharing, LowMemory, LowDisk, NoHelper, Damaged, OtherFormat };
  // Why a check run is due (U8, U23, U23a, the CT.log line): the stamps of the game's files the list was made from
  // differ, the game was started with another data root than the list's (with or without -dataPath), or both
  enum class CheckFor { Stamps, Root, Both };

  // The helper's last progress line (design 4.1): bytes of the banks read of all, the bank, clips so far, MB written
  struct Progress
  {
    uint64_t Done = 0, Total = 0;
    int Bank = 0, Banks = 0, Clips = 0, MB = 0;
    std::string BankName;                 // its short name ("-" or "" during the superbundle pass: Bank 0)
  };

  struct State
  {
    game_anims::Now Now = game_anims::Now::None;   // (qualified: the member has the type's name)
    std::shared_ptr<Index const> List;    // the list in use (every state can have one: a failed reading keeps it)
    Why Failure = Why::None;
    std::string Message;                  // Generic: U14's %s; Damaged: U20's %s; LowDisk: the drive ("C:", VolumeOf)
    bool CanRetry = false;                // U15 "Try again"
    bool Stale = false;                   // U23: the list may not match the game's banks now (StaleWhat: U23's %s)
    std::string StaleWhat;
    CheckFor StaleReason = CheckFor::Stamps;   // Stale: why its check ran (U23's wording)
    bool StaleUnchecked = false;          // Stale: the check couldn't run (StaleWhat is U23a, which says why)
    CheckFor CheckReason = CheckFor::Stamps;   // Checking: why the check runs (U8's wording)
    uint32_t OlderDecoderClips = 0;       // U24: made by an older helper, which couldn't read this many of the clips
    Progress Running;                     // Building / Checking
    int SharingFailed = 0, Banks = 0;     // U16: banks Windows refused while the game runs, of the data banks
    std::string ByHandCommand;            // U16a: the command "Read with the game closed.cmd" runs (UTF-8)
    double LeftGB = 0, NeedGB = 0, FreeGB = 0;  // U17 / U14i (Windows' commit left), U17 (needed), U18 (disk free)
    std::wstring DataRoot;                // the game's data root (the game folder when not from -dataPath)
    bool DataRootFromCommandLine = false;
  };

  // The state now (a copy; any thread)
  State Get();
  // The first call of a session reads the list (the index loader); later calls do nothing
  void Touch();
  // "Read them from the game's files" / "Try again" / "Read them again": a build run (nothing if a thread is busy)
  void StartReading();
  // Ends a helper running at once (waits up to 1 s for it to be gone) and stops any check from starting by itself
  // until StartReading. Only the tab's Stop button calls it (nothing calls it at the game's end: a helper still
  // running then dies with the game, through its job's kill-on-close).
  void Stop();
  // Every frame (pose_editor::Update, g_ClipRealDt): counts the game's frames over 50 ms while a helper runs (L4)
  void OnFrame(double realDt);
  // A worker thread (the loader or a run) is still going: after Stop, a shutdown that unloads the DLL can wait for
  // this to turn false (it does within about 0.1 s of the helper's end: the answer, the log and the list read)
  bool Busy();

  // One clip of a list (pose_editor's clip thread): the commit floor and the live budget checked before anything is
  // allocated, the blob read and checked (game_anims_cache::ReadBlob), then made playable (pose_game_clips::FromBlob);
  // the budget comes back when the Data goes (pose_game_clips::OnFree). Null if not, and why: the whole message for
  // g_ClipMessage, U52 ("<label> couldn't be read: ...") or U53 ("<label> wasn't read: ..."), label "<name>[ #n]".
  std::shared_ptr<pose_game_clips::Data const> ReadClip(Index const& list, uint32_t row, std::string& why);
  const size_t LiveCap = 32u << 20;       // the game clips held at once, in all (their blobs' bytes)
  size_t LiveBytes();

  const unsigned long long StartFloor = 1342177280ull;  // 1.25 GB of Windows' commit left: 0.25 reading + 1 kept
  const unsigned long long RunFloor = 1073741824ull;    // a helper running is ended under 1 GB
  const unsigned long long ClipFloor = 1073741824ull;   // a clip is read only with 1 GB + its bytes left
  const unsigned long long DiskFloor = 1288490189ull;   // 1.2 GB free on the folder's drive for a build (GB = 2^30)
  const unsigned long long HelperMemoryLimit = 256ull << 20;  // the helper's job: ProcessMemoryLimit
  const unsigned long long DeadlineMs = 60ull * 60ull * 1000ull;  // a helper running is ended after 60 minutes
  // Filled in from the measured run (Part 3); 0 = not measured (the texts then say so)
  extern const unsigned long long TestPcBytes;
  extern const double TestPcSeconds;

  // Replaceable (the tests, the Pose window harness)
  extern unsigned long long (*CommitLeft)();             // GlobalMemoryStatusEx ullAvailPageFile (~0: not known)
  extern unsigned long long (*FreeBytes)(std::wstring const& folder);   // GetDiskFreeSpaceExW (~0: not known)
  // CreateProcessW at IDLE_PRIORITY_CLASS | CREATE_NO_WINDOW | CREATE_SUSPENDED in folder; *process: its handle (the
  // caller closes it). The caller assigns it to the job, then resumes its threads. False: GetLastError says why.
  extern bool (*StartHelper)(std::wstring const& exe, std::wstring const& line, std::wstring const& folder, void** process);
  extern std::wstring (*CommandLine)();                  // GetCommandLineW

  // Sets the state shown (the harness; marks the session's list as read, so Touch starts nothing)
  void ForTests_Set(State const& s);

  // ---- The parts below are for the tests (and what the module itself uses), not for the UI

  // The data root from a command line (CommandLineToArgvW's rules): the argument after "-dataPath" (any case),
  // absolute, or relative to gameFolder; normalised (GetFullPathNameW, no trailing backslash but a drive's). The value
  // is cut at a '"' (a path holds none: "D:\x\" reads as D:\x" by those rules, the rest of the line after it).
  enum class RootFrom { GameFolder, CommandLine, NoValue };   // NoValue: -dataPath was the last argument (or "")
  RootFrom DataRootOf(std::wstring const& commandLine, std::wstring const& gameFolder, std::wstring& root);

  // One quoted argument as CommandLineToArgvW reads it back (backslashes before the closing quote doubled)
  std::wstring Quote(std::wstring const& s);
  // The helper's arguments after its exe: build|check --game "<game>" --data "<root or empty>" --out "<out>" [--by-hand]
  std::wstring HelperArgs(bool build, std::wstring const& game, std::wstring const& data, std::wstring const& out,
    bool byHand);
  // "Read with the game closed.cmd"'s bytes (UTF-8, no BOM, CRLF; % doubled in the command), and the command it runs
  std::string ByHandFile(std::wstring const& exe, std::wstring const& game, std::wstring const& data,
    std::wstring const& out, std::string* command = nullptr);
  const wchar_t* const ByHandName = L"Read with the game closed.cmd";

  // result.txt (design 4.1), one line
  struct HelperResult
  {
    enum Kind { Unknown, Ok, Kept, Error, Same, Changed };
    Kind What = Unknown;
    uint32_t Rows = 0, Playable = 0;      // ok
    uint64_t ClipsBytes = 0;
    double Seconds = 0;
    int BanksRead = 0, BanksFailed = 0, BanksSharing = 0;   // ok (failed, sharing: kept too)
    std::string Word, Text;               // error <word> <text>
    int ChangedCount = 0;                 // changed <n> <names>
    std::vector<std::string> Names;
    std::string Line;                     // the line itself (the log)
  };
  bool ParseResult(std::string const& text, HelperResult& r);
  // progress.txt (design 4.1), with no allocation: "<done> <total> <bank> <banks> <clips> <MB> <name>"
  struct ProgressLine
  {
    unsigned long long Done = 0, Total = 0;
    int Bank = 0, Banks = 0, Clips = 0, MB = 0;
    char Name[128] = {};
  };
  bool ParseProgress(char const* text, size_t bytes, ProgressLine& p);

  // CT.log's privacy (CT.log goes into bug reports; the UI and helper.log keep their paths): every line this module
  // writes is masked by MaskPaths before util::log gets it, as "%s". Each path's spellings: either slash, any case
  // (CompareStringOrdinal's), with or without a \\?\ (\\?\UNC\ for a share) prefix; the longest first; a path is
  // masked only where it ends (the next character not a letter, a digit or '_', past ASCII a letter or digit as
  // Windows types it: "D:\Games\MEC" isn't masked in "D:\Games\MEC2", nor in "D:\Games\MECe" with an accented e, but it
  // is before "-", " ", "." or a punctuation mark past ASCII). A path that ends in its separator (a drive's root) keeps
  // it after its token ("<game>\Data"). A line with none of them comes back byte for byte (bytes that aren't UTF-8
  // included). Files of the tools' read in for CT.log (helper.log, result.txt) are cut at a line's end before this.
  struct PathMask
  {
    std::wstring Path;                    // a full path (no trailing slash but a drive's own)
    char const* Token;                    // what it becomes
  };
  std::string MaskPaths(std::string const& line, std::vector<PathMask> const& masks);
  // The masks of a line: the game folder <game>; the data root <data root>, a list's own other data root (L2) <the
  // list's data root> and the tools' folder (the game's current folder, which holds Cinematic Tools and so the
  // helper's --out: the game folder itself when the game is started as usual) <tools folder>, each only when outside
  // the game folder (inside, <game> covers it) and once; the Windows account's folder (USERPROFILE) %USERPROFILE%.
  // Empty paths are left out.
  std::vector<PathMask> MasksFor(std::wstring const& game, std::wstring const& root, std::wstring const& listRoot,
    std::wstring const& profile, std::wstring const& tools = std::wstring());
  // L1's (and L2's) name of a data root, with no path: "the game folder", "<its path relative to the game folder> in
  // the game folder", or "a folder outside the game folder" (a \\?\ or \\.\ prefix of either taken off first)
  std::string RootWhere(std::wstring const& root, std::wstring const& game);
  // The drive a folder is on, for U18 ("C:"; a share or a volume mounted in a folder as Windows names its volume);
  // when Windows can't say (GetVolumePathNameW fails) the folder itself, and *known false
  std::string VolumeOf(std::wstring const& folder, bool* known = nullptr);
  // VolumeOf's answer as CT.log has it (L3, the low-disk line): a drive ("C:"); "?" when Windows couldn't say (known
  // false); a share's or a folder-mounted volume's own path is a path, so it is named: "the volume Cinematic Tools is on"
  std::string VolumeForLog(std::string const& volume, bool known);

  // Tests only: the deadline (0: DeadlineMs); everything of this session forgotten (no thread may be busy)
  void ForTests_Deadline(unsigned long long ms);
  void ForTests_Reset();
}
