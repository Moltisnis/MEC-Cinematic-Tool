#pragma once
// GameAnimsHelper: the build and check commands (the Game animations design, GameAnims_2026-11-25\design_round\
// final.md, 4.1, 4.2, 4.6, 4.9, 4.10). main.cpp holds the command line, helper.lock, helper.log and the free-space
// check, then calls these with the roots it found.
//
// build: every animation bank of the game's superbundles, in order (the main bank, the other level banks, then the
// rest by full name), each rebuilt from the cas files into the GD stream parser; each animation is decoded as it
// arrives and its blob written to clips.tmp; at the end the DOF map, the rows and index.tmp; then the keep-old rule
// and the renames over clips.bin and index.bin. progress.txt while it runs (at most every 250 ms), result.txt at the
// end (one line), warnings in helper.log.
// check: the superbundles only; each bank's res sha1 against index.bin: "same" (index.bin rewritten with fresh stamps
// and the data root, the same BuildId) or "changed <n> <short names>".
//
// The main bank and the other level banks are found by where they're listed, not by name: a level bank is listed in
// its level's own bundle (the bundle is "win32/" + the superbundle's path); the main bank is the largest of them.
// Measured 2026-11-29: exactly 2 such banks with data, the main bank (295 MB) and one other level bank (1.7 MB).
#include "Sb.h"
#include <functional>
#include <string>

namespace build
{
  struct Env
  {
    std::wstring Game, Data, Out;                         // --game, --data (as given), --out (a full path)
    bool ByHand = false;
    std::function<void(std::string const&)> Log;          // a line for helper.log
    std::function<void(std::string const&)> Console;      // text for the console (stdout)
    std::function<void(std::string const&)> Error;        // text for stderr
    std::function<bool(std::string const&)> Result;       // result.txt's one line (result.tmp, then renamed)
  };

  // Exit codes: 0 (ok, kept, same, changed), 1 (error: result.txt says why).
  int Build(Env const& e, sb::Roots const& roots);
  int Check(Env const& e, sb::Roots const& roots);

  const char ResultMagic[] = "MECGAH1";
  const char ToolsVersion[] = "GameAnimsHelper.exe 1, built " __DATE__;   // the index's ToolsVersion (CT.log's L1)
}
