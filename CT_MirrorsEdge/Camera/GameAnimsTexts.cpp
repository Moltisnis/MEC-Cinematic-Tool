#include "GameAnimsTexts.h"
#include "PoseGameClips.h"
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

// GAME > Pose > Game animations: the tab's texts (design section 8). Pure: no ImGui, no Windows.

namespace gaf = game_anims_format;

namespace
{
  std::string Fmt(char const* format, ...)
  {
    char buffer[1024];
    va_list a;
    va_start(a, format);
    int n = vsnprintf(buffer, sizeof(buffer), format, a);
    va_end(a);
    if (n < 0)
      return std::string();
    if (static_cast<size_t>(n) < sizeof(buffer))
      return std::string(buffer, static_cast<size_t>(n));
    std::string s(static_cast<size_t>(n) + 1, '\0');
    va_start(a, format);
    vsnprintf(&s[0], s.size(), format, a);
    va_end(a);
    s.resize(static_cast<size_t>(n));
    return s;
  }

  char const* Body(char const* label)
  {
    return label && *label ? label : "the body";
  }

  const double GB = 1073741824.0, MB = 1048576.0;

  // "1 key", "3 keys"
  std::string Keys(uint32_t keys)
  {
    return Fmt("%u key%s", keys, keys == 1 ? "" : "s");
  }

  // (a row with no keys has no animation data at all: no anim found, or its bank failed; it is no pose either)
  bool IsSingle(gaf::RowRec const& r)
  {
    return r.Keys > 0 && (r.Codec == gaf::CodecFram || r.Keys == 1 || (r.Kinds & gaf::KindSinglePose) != 0);
  }

  // Its channels were read (decoded), so its channel counts are its own: not for curves, a failed bank, failed checks
  // or no data, whose counts are 0 though the clip has bones
  bool Decoded(gaf::RowRec const& r)
  {
    return r.Status == gaf::StatusPlayable || r.Status == gaf::StatusUnnamed || r.Status == gaf::StatusEmpty;
  }

  double Seconds(gaf::RowRec const& r)
  {
    return r.Fps > 0.f && std::isfinite(r.Fps) ? r.EndFrame / static_cast<double>(r.Fps) : 0.0;
  }

  // U3b / U3c
  std::string TestPcSize(unsigned long long testPcBytes)
  {
    if (testPcBytes > 0)
      return Fmt("about %s on the tools' test PC", game_anims_texts::SizeText(testPcBytes).c_str());
    return "its size on this PC shows once they're read";
  }

  uint16_t DataBank(gaf::RowRec const& r)
  {
    return r.AnimBank != 0xFFFF ? r.AnimBank : r.Bank;
  }
}

namespace game_anims_texts
{
  char const* const TabLabel = "Game animations";
  char const* const ReadButton = "Read them from the game's files";
  char const* const StopButton = "Stop##GameAnimsStop";
  char const* const StopTip = "Ends GameAnimsHelper.exe now; nothing of this reading is kept (a list made before stays).";
  char const* const TryAgain = "Try again";
  char const* const ReadAgain = "Read them again";

  // ---------------------------------------------------------------- helpers

  std::string Utf8(std::wstring const& w)
  {
    std::string s;
    s.reserve(w.size());
    for (size_t i = 0; i < w.size(); ++i)
    {
      uint32_t c = static_cast<uint16_t>(w[i]);
      if (c >= 0xD800 && c <= 0xDBFF && i + 1 < w.size() && static_cast<uint16_t>(w[i + 1]) >= 0xDC00 &&
        static_cast<uint16_t>(w[i + 1]) <= 0xDFFF)
      {
        c = 0x10000 + ((c - 0xD800) << 10) + (static_cast<uint16_t>(w[i + 1]) - 0xDC00u);
        ++i;
      }
      else if (c >= 0xD800 && c <= 0xDFFF)
        c = 0xFFFD;
      if (c < 0x80)
        s += static_cast<char>(c);
      else if (c < 0x800)
      {
        s += static_cast<char>(0xC0 | (c >> 6));
        s += static_cast<char>(0x80 | (c & 0x3F));
      }
      else if (c < 0x10000)
      {
        s += static_cast<char>(0xE0 | (c >> 12));
        s += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        s += static_cast<char>(0x80 | (c & 0x3F));
      }
      else
      {
        s += static_cast<char>(0xF0 | (c >> 18));
        s += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        s += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        s += static_cast<char>(0x80 | (c & 0x3F));
      }
    }
    return s;
  }

  double Down(double v, int decimals)
  {
    if (!std::isfinite(v))
      return 0.0;
    double scale = std::pow(10.0, decimals);
    // (a tiny lift first, so a figure that is exactly x.yz in binary's nearest isn't taken down a step)
    return std::floor(v * scale + 1e-9) / scale;
  }

  std::string SizeText(unsigned long long bytes)
  {
    if (bytes < 10ull * 1048576ull)
      return Fmt("%.1f MB", bytes / MB);
    if (bytes < 1073741824ull)
      return Fmt("%.0f MB", bytes / MB);
    return Fmt("%.2f GB", bytes / GB);
  }

  std::string DurationText(double seconds)
  {
    if (!std::isfinite(seconds) || seconds < 0.0)
      seconds = 0.0;
    long long whole = static_cast<long long>(std::floor(seconds + 0.5));
    if (whole < 60)
      return Fmt("%lld s", whole);
    return Fmt("%lld min %lld s", whole / 60, whole % 60);
  }

  // ---------------------------------------------------------------- U3

  std::string Help(game_anims::State const& s, unsigned curves, unsigned additive)
  {
    return Help(s, curves, additive, game_anims::TestPcBytes);
  }

  std::string Help(game_anims::State const& s, unsigned curves, unsigned additive, unsigned long long testPcBytes)
  {
    std::string size;
    bool list = s.List && s.List->File.Loaded();
    if (list)
    {
      unsigned long long bytes = static_cast<unsigned long long>(s.List->File.Header().FileBytes) +
        s.List->File.Header().ClipsBytes;
      size = Fmt("%s on this PC", SizeText(bytes).c_str());               // U3a
    }
    else
      size = TestPcSize(testPcBytes);                                    // U3b, U3c
    std::string text = Fmt("The game's own animations: the single clips in its animation banks, read from the game's "
      "files on this PC. GameAnimsHelper.exe (it comes with the tools) reads them once, outside the game at idle "
      "priority, and keeps them in the game folder's Cinematic Tools\\GameAnimations (%s); nothing of the game's is in "
      "the tools' download. Pick one to play it on the held character, with the same controls as the Clip tab's (a clip "
      "picked here takes the place of one from there, and the other way round).", size.c_str());
    text += "\n\nA clip turns each bone it has by the bone's name, as the game stores its turns: only the face is fitted. "
      "The game's human skeletons share their bones' names, but a clip's moves carry the lengths of the skeleton it was "
      "made on, and the game doesn't say which: so the bones keep the character's own lengths (Bone lengths changes "
      "that), except the Hips' place and height, which are the clip's. Bone scales aren't played. Bones the clip "
      "doesn't have keep the pose taken. It faces the way the character faced when it was put on; turn the Hips to turn "
      "it. A clip plays its own frames at its controller's frame rate; where its controller gives the game more time "
      "than its frames (the mouse on the clip says so), what the game does with it isn't known.";
    text += "\n\nGreyed out, with why (tick List those that can't play here to see them): ";
    if (list)
      text += Fmt("clips stored as curves (%u), a kind the tools can't read yet; the additive ones (%u: they add to "
        "another animation);", curves, additive);
    else
      text += "clips stored as curves, a kind the tools can't read yet; the additive ones (they add to another "
        "animation);";
    text += " and those none of whose bones the held character has (the drone's, the pigeons', the bear robot's, "
      "props'). The groups are guessed from the clips' names. The game's sequences (clips it plays one after another) "
      "aren't listed. Dialog clips (VO_...) move the face too, but their sound isn't played (the Voice tab plays a sound "
      "file); first-person clips (..._1p) were made to be seen from Faith's eyes, and their camera isn't played.";
    return text;
  }

  void Counts(game_anims::Index const& l, unsigned& curves, unsigned& additive)
  {
    curves = additive = 0;
    for (uint32_t i = 0; i < l.File.RowCount(); ++i)
    {
      gaf::RowRec const& r = l.File.Row(i);
      if (r.Status == gaf::StatusNotYetCurv)
        ++curves;
      if (r.Kinds & gaf::KindAdditive)
        ++additive;
    }
  }

  // ---------------------------------------------------------------- the state block

  std::string NotGame(std::string const& root)
  {
    return Fmt("the game's files weren't found in %s (no Win32\\gameconfigurations\\*\\cas.cat under Data or Patch)",
      root.c_str());
  }

  std::string CouldNotWrite(std::string const& file)
  {
    return Fmt("couldn't write Cinematic Tools\\GameAnimations\\%s (is the disk full?)", file.c_str());
  }

  std::string HelperOutOfMemory()
  {
    return "GameAnimsHelper.exe ran out of memory (it may use at most 256 MB)";
  }

  std::string AnotherReading()
  {
    return "another reading is running (a second game started?)";
  }

  std::string NoBanks(std::string const& why)
  {
    return Fmt("none of the game's animation banks could be read (%s)", why.c_str());
  }

  std::string NoAnswer(unsigned long code)
  {
    return Fmt("GameAnimsHelper.exe ended (code 0x%08lX) without an answer", code);
  }

  std::string NotStarted(unsigned long error)
  {
    return Fmt("GameAnimsHelper.exe couldn't be started (error %lu)", error);
  }

  std::string TooLong()
  {
    return "it took over 60 minutes and was stopped";
  }

  std::string StoppedLowMemory(double leftGB)
  {
    return Fmt("it was stopped: Windows had %.2f GB of memory left to give, under the 1 GB kept for the game",
      Down(leftGB, 2));
  }

  std::string ListKept(int fewer, int failed, int sharing)
  {
    std::string why = sharing > 0
      ? Fmt("%d of its banks couldn't be read, %d of them refused by Windows while the game runs", failed, sharing)
      : Fmt("%d of its banks couldn't be read: CT.log has why", failed);
    return Fmt("the tools' list was kept: this reading had %d banks fewer (%s)", fewer, why.c_str());
  }

  std::string ChangedBanks(int count, std::vector<std::string> const& names)
  {
    std::string text = Fmt("%d of them", count);
    size_t shown = names.size() < 3 ? names.size() : 3;
    for (size_t i = 0; i < shown; ++i)
      text += (i == 0 ? ": " : ", ") + names[i];
    if (shown > 0 && (names.size() > shown || static_cast<size_t>(count) > shown))
      text += ", ...";
    return text;
  }

  std::string CheckCouldNotRun(std::string const& why)
  {
    return CheckCouldNotRun(why, game_anims::CheckFor::Stamps);
  }

  std::string CheckCouldNotRun(std::string const& why, game_anims::CheckFor reason)
  {
    switch (reason)
    {
    case game_anims::CheckFor::Root:
      return "it was made from another data root, and the check couldn't run: " + why;
    case game_anims::CheckFor::Both:
      return "its files changed and it was made from another data root, and the check couldn't run: " + why;
    default:
      return "its files changed, and the check couldn't run: " + why;
    }
  }

  std::string StateLine(game_anims::State const& s)
  {
    using game_anims::Now;
    using game_anims::Why;
    switch (s.Now)
    {
    case Now::None:
      return "The game's animations haven't been read on this PC yet.";                 // U4
    case Now::Loading:
      return "Reading the list...";                                                     // U7
    case Now::Checking:                                                                 // U8, by why the check runs
      if (s.CheckReason == game_anims::CheckFor::Root)
        return "The game was started with another data root than the list's: checking whether its animation banks "
          "differ...";
      if (s.CheckReason == game_anims::CheckFor::Both)
        return "The game's files changed since the list was made, and the game was started with another data root "
          "than the list's: checking whether its animation banks differ...";
      return "The game's files changed since the list was made: checking whether its animation banks did...";
    case Now::Building:
      return Fmt("Reading the game's animations: %d clips so far, %d MB written.", s.Running.Clips, s.Running.MB);  // U10
    case Now::Stopped:
      return "The reading was stopped.";                                                // U13
    case Now::Ready:
      return std::string();
    case Now::Failed:
      break;
    }
    switch (s.Failure)
    {
    case Why::Sharing:                                                                  // U16
      return Fmt("%d of the game's %d animation banks couldn't be read while the game runs (Windows refused them: "
        "another program, most likely the game, has their files open without sharing). Close the game, then run "
        "Cinematic Tools\\GameAnimations\\Read with the game closed.cmd (in the game folder); the list is used the next "
        "time the game starts.", s.SharingFailed, s.Banks);
    case Why::LowMemory:                                                                // U17
      return Fmt("Not started: Windows has %.2f GB of memory left to give, and a reading needs %.2f GB of it (0.25 GB "
        "for the reading, 1 GB kept for the game, which ends itself when Windows has none left): close other programs, "
        "then Try again.", Down(s.LeftGB, 2), Down(s.NeedGB, 2));
    case Why::LowDisk:                                                                  // U18
      return Fmt("Not started: %s has %.1f GB free, and a reading needs up to 1.2 GB there (the new list is written "
        "beside the old one until it's done).", s.Message.c_str(), Down(s.FreeGB, 1));
    case Why::NoHelper:                                                                 // U19
      return "Cinematic Tools\\GameAnimations\\GameAnimsHelper.exe isn't there: it comes with the tools' download.";
    case Why::Damaged:                                                                  // U20
      return Fmt("The list in Cinematic Tools\\GameAnimations couldn't be used (%s).", s.Message.c_str());
    case Why::OtherFormat:                                                              // U22
      return "The list in Cinematic Tools\\GameAnimations was made by another version of the tools: Read them again.";
    case Why::None:
    case Why::Generic:
      break;
    }
    return "The game's animations couldn't be read: " + s.Message;                       // U14
  }

  std::string ButtonTip(game_anims::State const& s)
  {
    return ButtonTip(s, game_anims::TestPcBytes, game_anims::TestPcSeconds);
  }

  std::string ButtonTip(game_anims::State const& s, unsigned long long testPcBytes, double testPcSeconds)
  {
    std::string root = s.DataRootFromCommandLine
      ? Fmt("%s, from -dataPath on its command line", Utf8(s.DataRoot).c_str())        // U6b
      : std::string("its Data and Patch folders");                                       // U6a
    std::string took = testPcSeconds > 0.0
      ? Fmt(" It took %s on the tools' test PC with the game closed and its files already in Windows' cache (a first "
        "read from disk wasn't timed).", DurationText(testPcSeconds).c_str())                                   // U6c
      : std::string();
    return Fmt("Starts GameAnimsHelper.exe outside the game, at idle priority and low disk priority. It reads the game's "
      "animation banks from the files the game was started with (%s), changing nothing there, and writes the list and "
      "the clips to Cinematic Tools\\GameAnimations (%s).%s The game goes on meanwhile; Stop ends it at once.",
      root.c_str(), TestPcSize(testPcBytes).c_str(), took.c_str());
  }

  std::string Overlay(game_anims::State const& s)
  {
    if (s.Running.Bank <= 0)
      return "The game's file lists";
    return Fmt("Bank %d of %d: %s", s.Running.Bank, s.Running.Banks, s.Running.BankName.c_str());
  }

  float Fraction(game_anims::State const& s)
  {
    if (s.Running.Total == 0)
      return 0.f;
    double f = static_cast<double>(s.Running.Done) / static_cast<double>(s.Running.Total);
    return static_cast<float>(f < 0.0 ? 0.0 : (f > 1.0 ? 1.0 : f));
  }

  std::string SharingLine(game_anims::State const& s)
  {
    if (s.SharingFailed <= 0 || (s.Now == game_anims::Now::Failed && s.Failure == game_anims::Why::Sharing))
      return std::string();
    game_anims::State shown = s;
    shown.Now = game_anims::Now::Failed;
    shown.Failure = game_anims::Why::Sharing;
    return StateLine(shown);
  }

  std::string ByHandLine(game_anims::State const& s)
  {
    return s.ByHandCommand.empty() ? std::string() : "It runs: " + s.ByHandCommand;     // U16a
  }

  std::string StaleLine(game_anims::State const& s)
  {
    if (!s.Stale || !s.List)
      return std::string();
    // (the check couldn't run: nothing is known of the banks, and U23a, the %s, says why the check was due)
    if (s.StaleUnchecked)
      return Fmt("The game's animation banks may not match this list (%s): its clips may differ from the game's now.",
        s.StaleWhat.c_str());                                                           // U23 + U23a
    // (the check's answer: the banks that differ)
    if (s.StaleReason == game_anims::CheckFor::Root)
      return Fmt("The game was started with another data root than this list's, and the game's animation banks there "
        "differ from the list's (%s): its clips may differ from the game's now.", s.StaleWhat.c_str());  // U23 root
    if (s.StaleReason == game_anims::CheckFor::Both)
      return Fmt("The game's files changed since this list was made and the game was started with another data root "
        "than the list's, and the game's animation banks differ from the list's (%s): its clips may differ from the "
        "game's now.", s.StaleWhat.c_str());                                            // U23 both
    return Fmt("The game's animation banks changed since this list was made (%s): its clips may differ from the game's "
      "now.", s.StaleWhat.c_str());                                                     // U23
  }

  std::string OlderLine(game_anims::State const& s)
  {
    if (s.OlderDecoderClips == 0 || !s.List)
      return std::string();
    return Fmt("This list was made by an older GameAnimsHelper.exe, which couldn't read %u of the clips this one can.",
      s.OlderDecoderClips);                                                             // U24
  }

  // ---------------------------------------------------------------- the list

  std::string Label(game_anims::Index const& l, uint32_t row)
  {
    if (row >= l.File.RowCount())
      return std::string();
    gaf::RowRec const& r = l.File.Row(row);
    std::string s = l.File.Str(r.Name);
    if (r.Duplicate)
      s += Fmt(" #%u", static_cast<unsigned>(r.Duplicate));
    return s;
  }

  char const* BankShort(game_anims::Index const& l, uint16_t bank)
  {
    if (bank >= l.File.BankCount())
      return "";
    char const* name = l.File.Str(l.File.Bank(bank).Name);
    char const* slash = std::strrchr(name, '/');
    return slash ? slash + 1 : name;
  }

  bool SinglePose(gaf::RowRec const& r)
  {
    return IsSingle(r);
  }

  std::string Length(gaf::RowRec const& r)
  {
    if (r.Keys == 0)
      return std::string();   // (no animation data: neither a length nor a pose)
    if (IsSingle(r))
      return "pose";
    return Fmt("%.2f s", Seconds(r));
  }

  char const* CodecWord(uint32_t codec)
  {
    switch (codec)
    {
    case gaf::CodecRaw: return "uncompressed";
    case gaf::CodecDct: return "DCT-compressed";
    case gaf::CodecVbr: return "VBR-compressed";
    case gaf::CodecFram: return "a single pose";
    case gaf::CodecCurv: return "curves";
    default: return "of a kind the tools don't know";
    }
  }

  namespace
  {
    // U35 lines 2 and 3
    std::string Line2(game_anims::Index const& l, gaf::RowRec const& r)
    {
      std::string time = IsSingle(r) ? std::string("pose") : Fmt("%.2f s", Seconds(r));
      return Fmt("%s at %.0f fps, %s; %s; bank %s", time.c_str(), static_cast<double>(r.Fps), Keys(r.Keys).c_str(),
        CodecWord(r.Codec), BankShort(l, DataBank(r)));
    }

    std::string Line3(gaf::RowRec const& r)
    {
      std::string s = Fmt("%u bone turns (%u moving), %u bone moves (%u moving)", static_cast<unsigned>(r.Turns),
        static_cast<unsigned>(r.MovingTurns), static_cast<unsigned>(r.Moves), static_cast<unsigned>(r.MovingMoves));
      unsigned other = static_cast<unsigned>(r.NotPlayed) + r.Unnamed + r.FloatsDropped;
      if (other > 0)
        s += Fmt(", %u other channels not played (weights, speeds, scales)", other);
      return s;
    }
  }

  std::string Tooltip(game_anims::Index const& l, uint32_t row, char const* label, int matched, int clipTurns,
    bool rootDriven, bool faceOnly, char const* rootName)
  {
    if (row >= l.File.RowCount())
      return std::string();
    gaf::RowRec const& r = l.File.Row(row);
    char const* body = Body(label);
    // 1. its name, and its controller's when that differs
    std::string text = Label(l, row);
    std::string name = l.File.Str(r.Name), controller = l.File.Str(r.Controller);
    if (!controller.empty() && controller != name && controller != "ClipVirtualAsset")
      text += "  (its controller: " + controller + ")";
    // 2, 3 where they apply: 2 when its data's header was read (keys), 3 when its channels were
    bool decoded = Decoded(r);
    if (r.Keys > 0)
      text += "\n" + Line2(l, r);
    if (decoded)
      text += "\n" + Line3(r);
    // 4. on the body (its channels known); "part of the body" / "the face" only when it turns some of the body's bones
    if (decoded)
    {
      text += Fmt("\nOn %s: %d of its %d turned bones are %s's", body, matched, clipTurns, body);
      if (matched > 0 && faceOnly)
        text += " (the face only)";
      else if (matched > 0 && !rootDriven)
        text += Fmt("; it doesn't turn %s's %s (part of the body only)", body, rootName && *rootName ? rootName : "Hips");
    }
    // 5. kinds
    if (r.Kinds & gaf::KindTravels)
      text += "\nTravels: its trajectory moves (Hips: Follow the clip's travel)";
    if (r.Kinds & gaf::KindLoopFlag)
      text += "\nIts controller's looping flag is set";
    if (r.Kinds & gaf::KindDialog)
      text += "\nDialog: moves the face; its sound isn't played";
    if (r.Kinds & gaf::KindFirstPerson)
      text += "\nFirst-person: made to be seen from Faith's eyes";
    if (IsSingle(r))
      text += "\nA single pose";
    if (r.Target != gaf::NoString && *l.File.Str(r.Target))
      text += Fmt("\nMade for: %s", l.File.Str(r.Target));
    // 6. unknowns
    double controllerFrames = static_cast<double>(r.NumTicks) * static_cast<double>(r.TimeScale);
    if (r.Kinds & gaf::KindTicksTrim)
      text += Fmt("\nIts controller gives it %.0f frames, its data %u, and a trim offset of %g frames: the game adds the "
        "trim offset to the clip's time and holds the first frame before it (read in its code); that the controller's "
        "extra time is that hold is inferred. Here the data's own frames play.", controllerFrames,
        static_cast<unsigned>(r.EndFrame), static_cast<double>(r.TrimOffset));
    else if (r.Kinds & gaf::KindTrimmed)
      text += Fmt("\nIts trim offset is %g frames: the game adds it to the clip's time (read in its code); here it starts "
        "at its first frame.", static_cast<double>(r.TrimOffset));
    if (r.Kinds & gaf::KindTicksOther)
      text += Fmt("\nIts controller gives it %.0f frames (%g ticks x %g), which isn't its data's %u frames: how the game "
        "plays the difference isn't known; the data's own frames play.", controllerFrames,
        static_cast<double>(r.NumTicks), static_cast<double>(r.TimeScale), static_cast<unsigned>(r.EndFrame));
    if (r.Kinds & gaf::KindOddTimeScale)
      text += Fmt("\nIts controller's time scale is %.3g, where nearly all are 0.5 at 30 fps or 1 at 60: it plays at "
        "%.0f fps here; whether the game plays it faster or slower isn't known.", static_cast<double>(r.TimeScale),
        static_cast<double>(r.Fps));
    // 7. why it can't play
    std::string grey = Grey(l, row, label, matched);
    if (!grey.empty())
      text += "\n" + grey;
    return text;
  }

  std::string Grey(game_anims::Index const& l, uint32_t row, char const* label, int matched)
  {
    if (row >= l.File.RowCount())
      return std::string();
    gaf::RowRec const& r = l.File.Row(row);
    char const* body = Body(label);
    switch (r.Status)
    {
    case gaf::StatusNotYetCurv:
      return "Can't play: stored as curves, whose turns the tools can't read yet (their rotation form isn't known).";  // U36a
    case gaf::StatusNoData:
      return "Can't play: its animation data is in none of the game's banks.";                  // U36d
    case gaf::StatusBankFailed:
    {
      std::string why = l.File.Str(r.Why);
      if (why.empty() && r.AnimBank != 0xFFFF && r.AnimBank < l.File.BankCount())
        why = l.File.Str(l.File.Bank(r.AnimBank).Why);
      return Fmt("Can't play: its bank couldn't be read (%s).", why.c_str());                   // U36e
    }
    case gaf::StatusDecodeFailed:
      return Fmt("Can't play: its data didn't pass the tools' checks (%s).", l.File.Str(r.Why)); // U36f
    case gaf::StatusUnnamed:
      return "Can't play: its channels' bones couldn't be named.";                              // U36g
    case gaf::StatusEmpty:
    {
      unsigned all = static_cast<unsigned>(r.ListCount) + r.FloatsDropped, turns = r.Turns;
      unsigned others = all > turns ? all - turns : 0;   // (never below 0 on a row whose counts don't add up)
      return Fmt("Can't play: it turns no bones (only %u weights or other channels, which the tools don't play).",
        others);                                                                                // U36h
    }
    default:
      break;
    }
    if (r.Status != gaf::StatusPlayable)
      return Fmt("Can't play: its status in the list (%u) isn't one the tools know.", static_cast<unsigned>(r.Status));
    if (r.Kinds & gaf::KindAdditive)
      return "Can't play: an additive clip (it adds to another animation; the tools play whole poses).";  // U36b
    if (matched <= 0)                                                                           // U36c
    {
      char const* target = r.Target != gaf::NoString ? l.File.Str(r.Target) : "";
      if (*target)
        return Fmt("Can't play on %s: none of its bones are %s's (made for %s).", body, body, target);
      return Fmt("Can't play on %s: none of its bones are %s's.", body, body);
    }
    return std::string();
  }

  std::string Under(int listed, int all, int greyed, bool tick, char const* label)
  {
    if (listed <= 0)
      return "None to list: try another group, or clear the filter.";                           // U34
    if (tick)
      return Fmt("%d clips listed (of %d), %d of them greyed out.", listed, all, greyed);       // U33
    if (greyed <= 0)
      return Fmt("%d clips listed (of %d).", listed, all);
    return Fmt("%d clips listed (of %d); %d more can't play on %s.", listed, all, greyed, Body(label));   // U32
  }

  // ---------------------------------------------------------------- the clip on

  std::string Info(pose_clips::Clip const& c, pose_clips::Fit const& f, char const* label)
  {
    char const* body = Body(label);
    if (!f.Ok)
      return Fmt("\"%s\" (the game's, from %s): it can't play on %s: none of its bones are %s's.", c.Take.c_str(),
        c.GameBank.c_str(), body, body);
    int turned = f.Driven;
    bool single = c.Frames <= 1 || (c.Game && c.Game->Keys <= 1);
    if (single)
      return Fmt("\"%s\" (the game's, from %s): a single pose. %d of its bones turn %s's.", c.Take.c_str(),
        c.GameBank.c_str(), turned, body);
    uint32_t keys = c.Game ? c.Game->Keys : static_cast<uint32_t>(c.Frames);
    return Fmt("\"%s\" (the game's, from %s): %.2f s at %.0f fps (%s). %d of its bones turn %s's.", c.Take.c_str(),
      c.GameBank.c_str(), c.Length(), c.Fps, Keys(keys).c_str(), turned, body);
  }

  std::string InfoTip(game_anims::Index const& l, uint32_t row, pose_clips::Fit const& f)
  {
    if (row >= l.File.RowCount())
      return f.Report;
    gaf::RowRec const& r = l.File.Row(row);
    std::string text = Line2(l, r) + "\n" + Line3(r);
    if (!f.Report.empty())
      text += "\n" + f.Report;
    return text;
  }

  std::string Note(uint32_t codec)
  {
    switch (codec)
    {
    case gaf::CodecDct:                                                                          // U37a
      return "Its data is DCT-compressed: the tools' decoding of it was checked offline only, not yet against the game "
        "playing it.";
    case gaf::CodecVbr:                                                                          // U37b
      return "Its data is VBR-compressed: the tools' decoding of it was checked offline only, not yet against the game "
        "playing it.";
    case gaf::CodecFram:                                                                         // U37c
      return "A single pose: the order of its channels is taken to be the other kinds' (not checked against the game).";
    default:
      return std::string();
    }
  }

  std::string OnNowGame(char const* name)
  {
    return Fmt("On now: the game's animation %s (Game animations tab; picking a file here takes its place)",
      name ? name : "");                                                                         // U50
  }

  std::string OnNowFile(char const* name)
  {
    return Fmt("On now: the clip %s from the Clip tab (picking one here takes its place)", name ? name : "");   // U51
  }

  // ---------------------------------------------------------------- clip messages

  std::string Reading(char const* name)
  {
    return Fmt("Reading %s...", name ? name : "");                                               // U45
  }

  std::string ReadFailed(char const* name, std::string const& why)
  {
    return Fmt("%s couldn't be read: %s", name ? name : "", why.c_str());                       // U52
  }

  std::string LowMemoryForClip(double leftGB)
  {
    return Fmt("Windows has %.2f GB of memory left to give, and the tools keep 1 GB for the game: close other programs, "
      "then pick it again", Down(leftGB, 2));
  }

  std::string OverBudget(char const* name, size_t inUse, size_t need)
  {
    // (inUse counts every game clip held, the picked pose's own one too: it goes only once the new one is read)
    return Fmt("%s wasn't read: the game animations in use take %.1f MB already, and it needs %.1f MB more (at most "
      "32 MB in all): remove a game clip first, this pose's or another held pose's.", name ? name : "", inUse / MB,
      need / MB);                                                                                  // U53
  }

  std::string LetGo(char const* name)
  {
    return Fmt("%s was read, but its pose was let go meanwhile", name ? name : "");             // U54
  }

  // ================================================================ added for the Pose window's tab (Part 6)

  // ---------------------------------------------------------------- the list's controls

  char const* const FilterLabel = "Filter";                                                      // U25
  char const* const FilterTip = "Shows the clips whose names hold every word typed (any case).";  // U26
  char const* const ShowGreyLabel = "List those that can't play here";                           // U27
  char const* const GroupLabel = "Group";                                                        // U29
  char const* const GroupTip = "The groups are guessed from the clips' names (the game doesn't group them); a clip can "
    "be in several.";                                                                            // U30

  std::string ShowGreyTip(char const* label)
  {
    return Fmt("Also lists, greyed out, the clips that can't play on %s; the mouse on one tells why.", Body(label));  // U28
  }

  std::string GroupItem(int group, int count)
  {
    if (group < 0 || group >= gaf::GroupCount)
      return Fmt("All (%d)", count);                                                             // U29
    return Fmt("%s (%d)", gaf::GroupNames[group], count);
  }

  // ---------------------------------------------------------------- a game clip's own controls

  char const* const HipsLabel = "Hips";                                                          // U38
  char const* const HipsStay = "Stay in place (it turns, but doesn't travel)";
  char const* const HipsFollow = "Follow the clip's travel";
  char const* const HipsHelp = "The clip's travel is its trajectory bone's (AITrajectory's) movement, which the game "
    "uses to move characters that follow their animation. Either way the body turns as the clip turns.";   // U39
  char const* const LengthsLabel = "Bone lengths";                                               // U40
  char const* const LengthsItems[3] = { "The body's own (the face keeps its shape)",
    "The body's own (the face's moves from the pose taken)", "The clip's own (every move as the game stores it)" };
  char const* const LengthsHelp = "A clip's moves of its bones carry the lengths of the skeleton it was made on (the "
    "game doesn't say which). The body's own keeps the character's proportions. The first keeps the face's shape too: a "
    "clip made on another face only moves it (if that face isn't known, just the parts that move in the clip), and the "
    "eyes look at most 35 degrees off straight ahead, 20 up. The second lays the clip's change from its first frame on "
    "the pose taken's face. The clip's own plays every move as "
    "stored, which on a body of other proportions stretches or shortens its bones. The Hips' place and height are the "
    "clip's in each.";                                                                           // U41
  char const* const FaceLabel = "Face from the clip";                                            // U42
  char const* const FaceHelp = "On: the face moves with the clip, as Bone lengths says (a voice on the Voice tab then "
    "moves the mouth on top of it). Off: the face keeps the pose taken's, as with the Clip tab's clips. It starts on for "
    "clips that move the face, off for the others.";                                                        // U43
  char const* const BonesLabel = "Its bones";                                                    // U44

  std::string BoneLine(char const* name, bool turn, bool turnMoving, bool move, bool moveMoving, bool notBodys,
    char const* label)
  {
    std::string what;
    if (turn)
      what = turnMoving ? "turn (moving)" : "turn";
    if (move)
      what += std::string(turn ? ", " : "") + (moveMoving ? "move (moving)" : "move");
    if (notBodys)
      what += Fmt(" (not %s's)", Body(label));
    return Fmt("%s: %s", name ? name : "", what.c_str());                                       // U44
  }

  std::string MoreBones(int more)
  {
    return Fmt("... and %d more", more);                                                         // U44
  }

  // ---------------------------------------------------------------- the comparison (Diagnostics)

  char const* const CompareButton = "Compare with the game's own pose";                          // U46
  char const* const CompareHelp = "Finds the frame of this clip nearest to how the game itself animates this character "
    "now (its own animation under the pose, as the idle movement sees it; a clip whose last frame is past frame 500 is "
    "looked at every few frames, 501 of them at most), and writes to CT.log that frame and how near it is over the "
    "bones compared: the turns' median and 90 %, the bone that differs most, the legs' and spine's median, the median "
    "with the clip's turns conjugated, the root's heading and the moves' median. For checking the tools' reading of the "
    "game's clips. Needs Idle movement on (Options, with Amount above 0) and the clip paused or off, so that the game's "
    "own animation is seen.";                                                                    // U47
  char const* const CompareNone = "Not compared: no capture of the game's own pose in the last 0.5 s (tick Idle movement "
    "in Options, with Amount above 0, and pause the clip).";                                     // U49

  std::string CompareLine(Compared const& r)
  {
    return Fmt("Compared with the game's own pose: best frame %d (%.2f s), turns median %.2f deg over %d bones (CT.log "
      "has the rest).", r.Frame, r.Seconds, r.Median, r.Bones);                                  // U48
  }

  // ---------------------------------------------------------------- CT.log lines

  char const* CodecName(uint32_t codec)
  {
    switch (codec)
    {
    case gaf::CodecRaw: return "RAW";
    case gaf::CodecDct: return "DCT";
    case gaf::CodecVbr: return "VBR";
    case gaf::CodecFram: return "FRAM";
    case gaf::CodecCurv: return "CURV";
    default: return "?";
    }
  }

  std::string ReadLog(char const* label, char const* bank, uint32_t codec, uint32_t animId, uint32_t keys, int frames,
    double fps, int turns, int movingTurns, int moves, int movingMoves, size_t bytes, int ms, size_t liveBytes)
  {
    return Fmt("Pose: game clip read: %s (%s, %s 0x%x): %d keys over %d frames at %.0f fps, %d turns (%d moving), %d "
      "moves (%d moving), %d KB, read + check %d ms; game clips in memory %.1f MB", label ? label : "", bank ? bank : "",
      CodecName(codec), animId, static_cast<int>(keys), frames, fps, turns, movingTurns, moves, movingMoves,
      static_cast<int>(bytes >> 10), ms, liveBytes / MB);                                       // L6
  }

  std::string OnLog(char const* label, char const* body, unsigned long long entity, std::string const& report)
  {
    return Fmt("Pose: game clip %s on %s 0x%llX: %s", label ? label : "", body ? body : "", entity, report.c_str());  // L7
  }

  std::string CompareLog(char const* body, unsigned long long entity, char const* label, Compared const& r)
  {
    // (the best of the frames looked at: every one of a clip of up to 501 frames, else one in Step)
    std::string every = r.Step > 1 ? Fmt(", one in %d", r.Step) : std::string();
    return Fmt("Pose: game clip check (diagnostic) on %s 0x%llX: the game's own pose (captured %.2f s ago) vs %s: best "
      "frame %d (%.2f s, of %d frames looked at%s) over %d bones: turns median %.2f deg, 90 %% %.2f deg, worst %s %.1f "
      "deg; legs and spine median %.2f deg; with the clip's turns conjugated median %.2f deg; root heading %.1f deg off; "
      "moves the game animates: median %.1f mm over %d", body ? body : "", entity, r.Ago, label ? label : "", r.Frame,
      r.Seconds, r.Looked, every.c_str(), r.Bones, r.Median, r.P90, r.Worst.empty() ? "-" : r.Worst.c_str(), r.WorstDeg,
      r.LegsMedian, r.ConjugatedMedian, r.Heading, r.MovesMm, r.Moves);                         // L8
  }

  std::string CompareNoneLog(char const* body, unsigned long long entity)
  {
    return Fmt("Pose: game clip check (diagnostic) on %s 0x%llX: no capture of the game's own pose in the last 0.5 s",
      body ? body : "", entity);                                                                 // L8, its absence
  }
}
