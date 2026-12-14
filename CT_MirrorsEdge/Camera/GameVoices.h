#pragma once
// The game's voice lines ("+" > Voices > Game lines): GameVoicesHelper.exe lists them and makes picked ones into files
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace game_voices
{
  struct Line
  {
    std::string Key, File, Name, Category, Text, Chunk;
    uint32_t At = 0, Variation = 0, Variations = 0, Channels = 0;
    double Seconds = 0;
    std::string Lower;   // its name, shown name and subtitle in lower case (the search)
  };
  struct List
  {
    std::vector<Line> Lines;
    uint32_t Skipped = 0;   // rows that didn't read (left out)
  };

  enum class Now { None, Reading, Listing, Ready, Failed };
  struct State
  {
    Now What = Now::None;
    std::shared_ptr<List const> Lines;    // the list in use (a later run that fails keeps it)
    std::string Message;                  // Failed: why
    std::string Making;                   // the file being made now ("" none)
    unsigned Waiting = 0;                 // makings waiting after it
    bool HelperThere = false;
  };
  State Get();
  // The first call reads list.tsv when it's there (on the module's thread); later calls do nothing
  void Touch();
  // "Read the game's voice lines" / "Read them again": the helper's list run (nothing while one runs or waits)
  void StartListing();

  // The lines of list whose name or subtitle holds every word (spaces between them, any case): their indexes
  void Find(List const& list, std::string const& words, std::vector<uint32_t>& out);

  // A line's sound file: There (file: its name), Queued (TakeMade gives it, with tag, once made or failed) or Refused
  // (why)
  enum class Ask { There, Queued, Refused };
  Ask Want(Line const& line, int heldId, double at, std::string& why, unsigned tag = 0);
  const unsigned MaxWaiting = 8;

  struct Made { int HeldId = 0; double At = 0; std::string File; bool Ok = false; std::string Why; unsigned Tag = 0; };
  bool TakeMade(Made& m);

  // ---- The parts below are for the tests (and what the module itself uses)
  const char ListMagic[] = "MECGVH1";
  const unsigned long ListMs = 10ul * 60ul * 1000ul;   // a list run is ended after 10 minutes
  const unsigned long MakeMs = 3ul * 60ul * 1000ul;    // a making after 3
  const unsigned long long MaxListBytes = 64ull << 20;
  bool ParseList(std::string const& text, List& out, std::string& why);
  bool FileNameOk(std::string const& file);
  // result.txt's words after "MECGVH1 error <word> " (its text), or "" when it says ok or doesn't read
  std::string ResultError(std::string const& text, std::string* word = nullptr);
  // The helper's arguments after its exe
  std::wstring ListArgs(std::wstring const& game, std::wstring const& data, std::wstring const& out);
  std::wstring MakeArgs(std::wstring const& game, std::wstring const& data, std::wstring const& out,
    std::string const& chunk, uint32_t at, std::wstring const& to);

  // Written when Windows refused a game file while the game ran: the list run by hand, with the game closed
  const wchar_t ByHandName[] = L"Read the voice lines with the game closed.cmd";
  const char ByHandShown[] = "Read the voice lines with the game closed.cmd";
  std::string ByHandText(std::wstring const& exe, std::wstring const& game, std::wstring const& data, std::wstring const& out);

  // Replaceable (the tests): runs exe at idle priority in the module's job, up to timeoutMs; false with why
  extern bool (*RunHelper)(std::wstring const& exe, std::wstring const& args, std::wstring const& folder,
    unsigned long timeoutMs, unsigned long& exitCode, std::string& why);
  extern bool (*FileThere)(std::wstring const& path);
  extern std::wstring (*GameFolder)();   // the game exe's folder (GetModuleFileNameW)
  extern bool (*ReadFileText)(std::wstring const& path, unsigned long long most, std::string& text);
  extern bool (*StartThread)(void (*work)());   // false: none could be started
  // Tests only: everything of this session forgotten (no thread may be busy); WaitIdle: until no thread runs
  void ForTests_Reset();
  bool ForTests_WaitIdle(unsigned long ms);
}
