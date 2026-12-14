#pragma once
// GAME > Pose > Game animations: every text the tab shows (design section 8, the U-numbers), built by pure functions
// (no ImGui, no Windows) so the text truth table can call them. The strings are UTF-8 and may hold any character of a
// clip's or a path's name, '%' too: draw them with TextUnformatted / "%s", never as a format.
// TestPcBytes / TestPcSeconds (GameAnims.h) at 0 mean "not measured": the texts then use the design's 0 variant; the
// overloads that take them are the truth table's.
#include "GameAnims.h"
#include "GameAnimsFormat.h"
#include "PoseClips.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace game_anims_texts
{
  // ---- Fixed texts
  extern char const* const TabLabel;      // U1, U2 "Game animations"
  extern char const* const ReadButton;    // U5 "Read them from the game's files"
  extern char const* const StopButton;    // U11 "Stop##GameAnimsStop"
  extern char const* const StopTip;       // U12
  extern char const* const TryAgain;      // U15 "Try again"
  extern char const* const ReadAgain;     // U21 "Read them again"

  // ---- The heading's help (U3): the size of the list on this PC (U3a), or the test PC's (U3b) or none (U3c); with
  // no list the counts and their parentheses are left out
  std::string Help(game_anims::State const& s, unsigned curves, unsigned additive);
  std::string Help(game_anims::State const& s, unsigned curves, unsigned additive, unsigned long long testPcBytes);
  // U3's two counts from a list: the clips stored as curves, the additive ones
  void Counts(game_anims::Index const& l, unsigned& curves, unsigned& additive);

  // ---- The state block
  // The state's own line: U4 None, U7 Loading, U8 Checking (worded by CheckReason: the files changed, another data
  // root, or both), U10 Building, U13 Stopped, Failed: U14 (+ its %s, Message), U16 (Why::Sharing), U17, U18, U19,
  // U20, U22; "" for Ready
  std::string StateLine(game_anims::State const& s);
  std::string ButtonTip(game_anims::State const& s);                // U6 (the Read / Try again / Read them again button)
  std::string ButtonTip(game_anims::State const& s, unsigned long long testPcBytes, double testPcSeconds);
  std::string Overlay(game_anims::State const& s);                  // U9 the progress bar's overlay
  float Fraction(game_anims::State const& s);                       // U9 done / total, 0 .. 1
  std::string SharingLine(game_anims::State const& s);              // U16 when banks failed by sharing ("" if not, or
                                                                    // when StateLine is U16 already)
  std::string ByHandLine(game_anims::State const& s);               // U16a "It runs: %s" ("" if no command)
  // U23 ("" if not stale, or no list): the check's answer worded by StaleReason (the files changed, another data root,
  // or both), or "may not match" with U23a when the check couldn't run (StaleUnchecked)
  std::string StaleLine(game_anims::State const& s);
  std::string OlderLine(game_anims::State const& s);                // U24 ("" if not, or no list)

  // U14's %s (the runner's Message), U14a - U14j
  std::string NotGame(std::string const& root);                     // U14a
  std::string CouldNotWrite(std::string const& file);               // U14b
  std::string HelperOutOfMemory();                                  // U14c
  std::string AnotherReading();                                     // U14d
  std::string NoBanks(std::string const& why);                      // U14e
  std::string NoAnswer(unsigned long code);                         // U14f
  std::string NotStarted(unsigned long error);                      // U14g
  std::string TooLong();                                            // U14h
  std::string StoppedLowMemory(double leftGB);                      // U14i (rounded down)
  std::string ListKept(int fewer, int failed, int sharing);         // U14j (its %s: how many failed, and why)
  // U23's %s: the check's answer (U23), or why it couldn't run (U23a: "its files changed", "it was made from another
  // data root" or both, as the check's reason; the one-argument form: its files changed)
  std::string ChangedBanks(int count, std::vector<std::string> const& names);
  std::string CheckCouldNotRun(std::string const& why);
  std::string CheckCouldNotRun(std::string const& why, game_anims::CheckFor reason);

  // ---- The list
  std::string Label(game_anims::Index const& l, uint32_t row);      // "<name>[ #n]"
  char const* BankShort(game_anims::Index const& l, uint16_t bank); // its name after the last '/' ("" if none)
  bool SinglePose(game_anims_format::RowRec const& r);              // keys, and FRAM, one key, or KindSinglePose
  std::string Length(game_anims_format::RowRec const& r);           // U31 "%.2f s" (EndFrame / FPS), or "pose"; ""
                                                                    // for a row with no keys (no animation data)
  char const* CodecWord(uint32_t codec);                            // U35 line 2
  // U35, the row's tooltip (the lines that apply, '\n' between: line 2 when the row has keys, lines 3 and 4 when its
  // channels were read: Playable, Unnamed or Empty). label: the held body's name (null: "the body"); matched: the
  // clip's turned bones the body has; clipTurns: the clip's turned bones; rootDriven: the body's root turns; faceOnly:
  // every bone it turns is a face bone (both only said when matched > 0); rootName: the root's name (null: "Hips")
  std::string Tooltip(game_anims::Index const& l, uint32_t row, char const* label, int matched, int clipTurns,
    bool rootDriven, bool faceOnly, char const* rootName = nullptr);
  std::string Grey(game_anims::Index const& l, uint32_t row, char const* label, int matched);   // U36, "" if playable
  std::string Under(int listed, int all, int greyed, bool tick, char const* label);           // U32 - U34

  // ---- The clip on (DrawClipControls)
  std::string Info(pose_clips::Clip const& c, pose_clips::Fit const& f, char const* label);    // U37
  std::string InfoTip(game_anims::Index const& l, uint32_t row, pose_clips::Fit const& f);    // U37's tooltip
  std::string Note(uint32_t codec);                                 // U37a DCT, U37b VBR, U37c FRAM ("" for others)
  std::string OnNowGame(char const* name);                          // U50 (in the Clip tab)
  std::string OnNowFile(char const* name);                          // U51 (in the Game animations tab)

  // ---- Clip messages (g_ClipMessage)
  std::string Reading(char const* name);                            // U45
  std::string ReadFailed(char const* name, std::string const& why); // U52
  std::string LowMemoryForClip(double leftGB);                      // U52's memory why (rounded down)
  std::string OverBudget(char const* name, size_t inUse, size_t need);   // U53
  std::string LetGo(char const* name);                              // U54

  // ---- Helpers
  std::string Utf8(std::wstring const& w);                          // UTF-16 to UTF-8 (a lone surrogate: U+FFFD)
  double Down(double v, int decimals);                              // rounded down to that many decimals
  std::string SizeText(unsigned long long bytes);                   // "%.1f MB" under 10 MB, "%.0f MB", "%.2f GB"
  std::string DurationText(double seconds);                         // "%.0f s" under a minute, else "%d min %d s"

  // ==== Added for the Pose window's tab (Part 6): the list's controls, the game clip's controls, the comparison
  // with the game's own pose, and the CT.log lines L6 - L8

  // ---- The list's controls (U25 - U30)
  extern char const* const FilterLabel;   // U25 "Filter"
  extern char const* const FilterTip;     // U26
  extern char const* const ShowGreyLabel; // U27 "List those that can't play here"
  std::string ShowGreyTip(char const* label);                       // U28 (label: the held body's name; null: "the body")
  extern char const* const GroupLabel;    // U29 "Group"
  std::string GroupItem(int group, int count);                      // U29's items: group < 0 "All (%d)", else
                                                                    // "<GroupName> (%d)" (game_anims_format::GroupNames)
  extern char const* const GroupTip;      // U30

  // ---- A game clip's own controls (U38 - U44)
  extern char const* const HipsLabel;     // U38 the combo's label "Hips"
  extern char const* const HipsStay;      // U38 "Stay in place (it turns, but doesn't travel)"
  extern char const* const HipsFollow;    // U38 "Follow the clip's travel"
  extern char const* const HipsHelp;      // U39
  extern char const* const LengthsLabel;  // U40 "Bone lengths"
  extern char const* const LengthsItems[3];   // U40, in pose_game_clips::Lengths' order
  extern char const* const LengthsHelp;   // U41
  extern char const* const FaceLabel;     // U42 "Face from the clip"
  extern char const* const FaceHelp;      // U43
  extern char const* const BonesLabel;    // U44 the tree node "Its bones"
  const int BonesShown = 400;             // U44: lines at most
  // U44, one line: "<name>: turn[ (moving)][, move[ (moving)]][ (not <label>'s)]" ("move[ (moving)]" alone for a bone
  // the clip only moves); notBodys: the held body's skeleton has no bone of that name
  std::string BoneLine(char const* name, bool turn, bool turnMoving, bool move, bool moveMoving, bool notBodys,
    char const* label);
  std::string MoreBones(int more);                                  // U44 after BonesShown lines: "... and %d more"

  // ---- Diagnostics: the clip compared with the game's own pose (U46 - U49, L8)
  extern char const* const CompareButton; // U46 "Compare with the game's own pose"
  extern char const* const CompareHelp;   // U47
  struct Compared
  {
    double Ago = 0;                       // the capture's age (s)
    int Frame = 0;                        // the clip's frame nearest to it (of those looked at)
    double Seconds = 0;                   // that frame's time (s)
    int Looked = 0;                       // the frames looked at: 0, Step, 2 Step, ... up to the last (501 at most)
    int Step = 1;                         // 1 when the clip's last frame is 500 or under (every frame), else one in Step
    int Bones = 0;                        // the bones whose turns were compared
    double Median = 0, P90 = 0;           // their turns' differences (degrees)
    std::string Worst;                    // the bone that differs most, and by how much (degrees)
    double WorstDeg = 0;
    double LegsMedian = 0;                // the legs' and spine's median (degrees)
    double ConjugatedMedian = 0;          // with the clip's turns conjugated (degrees)
    double Heading = 0;                   // the root's heading, the tools' less the game's (degrees)
    double MovesMm = 0;                   // the moves the game animates: their median difference (mm), over Moves
    int Moves = 0;
  };
  std::string CompareLine(Compared const& r);                       // U48
  extern char const* const CompareNone;   // U49

  // ---- CT.log lines (L6 - L8)
  char const* CodecName(uint32_t codec);  // "RAW", "DCT", "VBR", "FRAM", "CURV" ("?" for any other)
  // L6 "Pose: game clip read: ..." (bank: its short name; frames: the clip's Frames; liveBytes: the game clips in memory)
  std::string ReadLog(char const* label, char const* bank, uint32_t codec, uint32_t animId, uint32_t keys, int frames,
    double fps, int turns, int movingTurns, int moves, int movingMoves, size_t bytes, int ms, size_t liveBytes);
  // L7 "Pose: game clip <label> on <body> 0x<entity>: <the fit's report>"
  std::string OnLog(char const* label, char const* body, unsigned long long entity, std::string const& report);
  // L8 (Diagnostics), at load and on U46: the comparison, or that there was no capture to compare with
  std::string CompareLog(char const* body, unsigned long long entity, char const* label, Compared const& r);
  std::string CompareNoneLog(char const* body, unsigned long long entity);
}
