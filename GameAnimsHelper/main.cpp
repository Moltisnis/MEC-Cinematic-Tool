// GameAnimsHelper.exe: reads the game's animation banks from its files, outside the game, for the tools' Pose window
// (Game animations tab). Started by the tools' DLL (build, check) at idle priority in a job of its own, or by hand.
// Read-only on the game's files; writes only to --out (dev-rebuild: to --to).
//
//   GameAnimsHelper.exe build --game "<game folder>" --data "<data root, or empty>" --out "<out folder>" [--by-hand]
//   GameAnimsHelper.exe check --game "<game folder>" --data "<data root, or empty>" --out "<out folder>"
//   GameAnimsHelper.exe dev-list --game "<game folder>" [--data "<data root>"]
//   GameAnimsHelper.exe dev-rebuild --game "<game folder>" [--data "<data root>"] --res <name> --to <file>
// Exit codes: 0 ok; 1 error (build / check: result.txt says why); 2 bad arguments; 3 another reading is running (or
// its helper.lock is still being deleted).
#include "Sb.h"
#include "Cas.h"
#include "Build.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cstdio>
#include <new>
#include <string>
#include <vector>

namespace
{
  const int ExitOk = 0, ExitError = 1, ExitBadArgs = 2, ExitLocked = 3;
  const unsigned long long NeedFreeBytes = 1288490189ull;   // 1.2 GB free on --out's drive (GB = 2^30, as the DLL's floors)
  using build::ResultMagic;

  // The thread's last NT status (ntdll's RtlGetLastNtStatus, in every Windows since XP; null if not found): an open of
  // a file being deleted fails with error 5 and STATUS_DELETE_PENDING, a folder of that name with error 5 and
  // STATUS_FILE_IS_A_DIRECTORY, a read-only file with error 5 and STATUS_ACCESS_DENIED
  typedef LONG(NTAPI* LastNtStatusFn)();
  const LONG StatusDeletePending = static_cast<LONG>(0xC0000056L);
  LastNtStatusFn LastNtStatusReader()
  {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll ? reinterpret_cast<LastNtStatusFn>(GetProcAddress(ntdll, "RtlGetLastNtStatus")) : nullptr;
  }

  // ---------------------------------------------------------------- console and log

  void Write(DWORD which, std::string const& s)
  {
    HANDLE h = GetStdHandle(which);
    if (!h || h == INVALID_HANDLE_VALUE || s.empty())
      return;
    DWORD mode = 0, n = 0;
    if (GetConsoleMode(h, &mode))
    {
      std::wstring w = sb::Wide(s);
      WriteConsoleW(h, w.data(), (DWORD)w.size(), &n, nullptr);
    }
    else
      WriteFile(h, s.data(), (DWORD)s.size(), &n, nullptr);
  }
  void Out(std::string const& s) { Write(STD_OUTPUT_HANDLE, s); }
  void Err(std::string const& s) { Write(STD_ERROR_HANDLE, s); }

  HANDLE g_Log = INVALID_HANDLE_VALUE;   // helper.log in --out (build and check)

  void Log(std::string const& line)
  {
    if (g_Log == INVALID_HANDLE_VALUE)
      return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::string s = sb::Fmt("%02u:%02u:%02u.%03u %s\r\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, line.c_str());
    DWORD n = 0;
    WriteFile(g_Log, s.data(), (DWORD)s.size(), &n, nullptr);
  }

  std::string OneLine(std::string s)
  {
    for (auto& c : s)
      if (c == '\r' || c == '\n')
        c = ' ';
    return s;
  }

  // result.txt: one line, written whole to result.tmp and renamed over result.txt (up to 10 tries 100 ms apart)
  bool WriteResult(std::wstring const& out, std::string const& line)
  {
    std::wstring tmp = sb::Join(out, L"result.tmp"), fin = sb::Join(out, L"result.txt");
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
      return false;
    std::string s = OneLine(line) + "\n";
    DWORD n = 0;
    bool ok = WriteFile(h, s.data(), (DWORD)s.size(), &n, nullptr) && n == s.size();
    CloseHandle(h);
    if (ok)
      for (int i = 0; i < 10; ++i)
      {
        if (MoveFileExW(tmp.c_str(), fin.c_str(), MOVEFILE_REPLACE_EXISTING))
          return true;
        Sleep(100);
      }
    DeleteFileW(tmp.c_str());
    return false;
  }

  bool GameRunning()
  {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
      return false;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof pe;
    bool found = false;
    if (Process32FirstW(snap, &pe))
      do
      {
        if (sb::SameNoCase(pe.szExeFile, L"MirrorsEdgeCatalyst.exe"))
          found = true;
      } while (!found && Process32NextW(snap, &pe));
    CloseHandle(snap);
    return found;
  }

  // ---------------------------------------------------------------- arguments

  struct Args
  {
    std::wstring Command, Game, Data, OutDir, Res, To;
    bool HasGame = false, HasData = false, HasOut = false, HasRes = false, HasTo = false, ByHand = false;
  };

  const char Usage[] =
    "GameAnimsHelper.exe build --game \"<game folder>\" --data \"<data root, or empty>\" --out \"<out folder>\" [--by-hand]\n"
    "GameAnimsHelper.exe check --game \"<game folder>\" --data \"<data root, or empty>\" --out \"<out folder>\"\n"
    "GameAnimsHelper.exe dev-list --game \"<game folder>\" [--data \"<data root>\"]\n"
    "GameAnimsHelper.exe dev-rebuild --game \"<game folder>\" [--data \"<data root>\"] --res <name> --to <file>\n"
    "Exit codes: 0 ok, 1 error, 2 bad arguments, 3 another reading is running.\n";

  bool Parse(int argc, wchar_t** argv, Args& a, std::string& why)
  {
    if (argc < 2)
    {
      why = "no command";
      return false;
    }
    a.Command = argv[1];
    bool build = a.Command == L"build", check = a.Command == L"check", list = a.Command == L"dev-list",
      rebuild = a.Command == L"dev-rebuild";
    if (!build && !check && !list && !rebuild)
    {
      why = "unknown command " + sb::Utf8(a.Command);
      return false;
    }
    for (int i = 2; i < argc; ++i)
    {
      std::wstring o = argv[i];
      if (o == L"--by-hand")
      {
        if (!build)
        {
          why = "--by-hand is for build only";
          return false;
        }
        if (a.ByHand)
        {
          why = "--by-hand given twice";
          return false;
        }
        a.ByHand = true;
        continue;
      }
      std::wstring* to = nullptr;
      bool* has = nullptr;
      bool allowed = false;
      if (o == L"--game") { to = &a.Game; has = &a.HasGame; allowed = true; }
      else if (o == L"--data") { to = &a.Data; has = &a.HasData; allowed = true; }
      else if (o == L"--out") { to = &a.OutDir; has = &a.HasOut; allowed = build || check; }
      else if (o == L"--res") { to = &a.Res; has = &a.HasRes; allowed = rebuild; }
      else if (o == L"--to") { to = &a.To; has = &a.HasTo; allowed = rebuild; }
      if (!to)
      {
        why = "unknown argument " + sb::Utf8(o);
        return false;
      }
      if (!allowed)
      {
        why = sb::Utf8(o) + " isn't for " + sb::Utf8(a.Command);
        return false;
      }
      if (*has)
      {
        why = sb::Utf8(o) + " given twice";
        return false;
      }
      if (i + 1 >= argc)
      {
        why = sb::Utf8(o) + " needs a value";
        return false;
      }
      std::wstring v = argv[++i];
      if (v.size() >= 2 && v[0] == L'-' && v[1] == L'-')
      {
        why = sb::Utf8(o) + " needs a value (it was followed by " + sb::Utf8(v) + ")";
        return false;
      }
      *to = v;
      *has = true;
    }
    if (!a.HasGame || a.Game.empty())
    {
      why = "--game is needed";
      return false;
    }
    if ((build || check) && (!a.HasOut || a.OutDir.empty()))
    {
      why = "--out is needed";
      return false;
    }
    if ((build || check) && !a.HasData)
    {
      why = "--data is needed (\"\" for the game folder)";
      return false;
    }
    if (rebuild && (!a.HasRes || a.Res.empty() || !a.HasTo || a.To.empty()))
    {
      why = "--res and --to are needed";
      return false;
    }
    return true;
  }

  // ---------------------------------------------------------------- build and check

  std::wstring g_OutDir;   // set once build / check hold helper.lock: where result.txt goes

  int ReadingError(char const* word, std::string const& text)
  {
    std::string line = sb::Fmt("%s error %s %s", ResultMagic, word, text.c_str());
    Log(line);
    if (!g_OutDir.empty() && !WriteResult(g_OutDir, line))
      Err("result.txt couldn't be written\n");
    Err(OneLine(line) + "\n");
    return ExitError;
  }

  // build and check themselves are in Build.cpp: what they write goes through these
  build::Env EnvOf(Args const& a)
  {
    build::Env e;
    e.Game = a.Game;
    e.Data = a.Data;
    e.Out = g_OutDir;
    e.ByHand = a.ByHand;
    e.Log = [](std::string const& line) { Log(line); };
    e.Console = [](std::string const& text) { Out(text); };
    e.Error = [](std::string const& text) { Err(text); };
    e.Result = [](std::string const& line) { return WriteResult(g_OutDir, line); };
    return e;
  }

  int Build(Args const& a, sb::Roots const& r)
  {
    return build::Build(EnvOf(a), r);
  }

  int Check(Args const& a, sb::Roots const& r)
  {
    return build::Check(EnvOf(a), r);
  }

  int Reading(Args const& a)
  {
    bool build = a.Command == L"build";
    std::wstring out = sb::FullPath(a.OutDir), game = sb::FullPath(a.Game);
    // (paths in the texts the DLL can copy into CT.log: relative to the game folder when under it, sb::ShowPath)
    std::string outShown = sb::ShowPath(out, game);
    if (!sb::IsDir(out))
    {
      // made here when it isn't there; a file of that name isn't a folder (CreateDirectoryW says ERROR_ALREADY_EXISTS)
      DWORD e = CreateDirectoryW(out.c_str(), nullptr) ? 0 : GetLastError();
      if (!sb::IsDir(out))
      {
        Err(sb::Fmt("%s error disk the folder %s couldn't be made (%s)\n", ResultMagic, outShown.c_str(),
          e == ERROR_ALREADY_EXISTS ? "a file has its name" : sb::Fmt("error %lu", e).c_str()));
        return ExitError;
      }
    }
    // helper.lock: one reading at a time; deleted by Windows when this process ends, however it ends. (The NT status of
    // a failure tells a lock still being deleted from other refusals that are error 5 too. The status reader is found
    // and the lock's path made first, so no call runs between the open and the reads of its error and its status:
    // no temporary is freed after CreateFileW returns)
    LastNtStatusFn lastStatus = LastNtStatusReader();
    const std::wstring lockPath = sb::Join(out, L"helper.lock");
    HANDLE lock = CreateFileW(lockPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE,
      nullptr);
    if (lock == INVALID_HANDLE_VALUE)
    {
      // any failure is "lock" with exit 3 (design 4.2). Another reading holds it (Windows refused by sharing), or the
      // last one's helper.lock is still being deleted (error 5 with STATUS_DELETE_PENDING: its handle closed, another
      // handle on it, an antivirus scanner's say, still open): nothing is written at all (no result.tmp / result.txt,
      // helper.log or progress.txt: they are that reading's; the DLL reads exit 3 with no answer as another
      // reading), only stderr. helper.lock couldn't be made for another reason (a folder of that name, a read-only
      // file, no rights): result.txt says why (no other reading holds the folder).
      const DWORD e = GetLastError();
      const LONG status = lastStatus ? lastStatus() : 0;
      if (e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION)
      {
        Err(sb::Fmt("%s error lock another reading is running (helper.lock: error %lu)\n", ResultMagic, e));
        return ExitLocked;
      }
      if (e == ERROR_ACCESS_DENIED && lastStatus && status == StatusDeletePending)
      {
        Err(sb::Fmt("%s error lock another reading has just ended: its helper.lock is still being deleted (error %lu): "
          "try again in a moment\n", ResultMagic, e));
        return ExitLocked;
      }
      std::string line = sb::Fmt("%s error lock helper.lock couldn't be made in %s (error %lu)", ResultMagic, outShown.c_str(), e);
      WriteResult(out, line);
      Err(line + "\n");
      return ExitLocked;
    }
    g_OutDir = out;
    g_Log = CreateFileW(sb::Join(out, L"helper.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
      FILE_ATTRIBUTE_NORMAL, nullptr);
    Log(sb::Fmt("GameAnimsHelper.exe %s: game %s, data root \"%s\", out %s%s", sb::Utf8(a.Command).c_str(),
      sb::Utf8(a.Game).c_str(), sb::Utf8(a.Data).c_str(), outShown.c_str(), a.ByHand ? ", by hand" : ""));
    if (a.ByHand && GameRunning())
    {
      Out("The game is running: its files may not be readable until it's closed.\n");
      Log("the game is running");
    }
    int code;
    if (build)
    {
      ULARGE_INTEGER avail, total, freeAll;
      if (!GetDiskFreeSpaceExW(out.c_str(), &avail, &total, &freeAll))
      {
        DWORD e = GetLastError();
        code = ReadingError("disk", sb::Fmt("the free space on %s couldn't be read (error %lu)", outShown.c_str(), e));
      }
      else if (avail.QuadPart < NeedFreeBytes)
        code = ReadingError("nodisk", sb::Fmt("%llu", (unsigned long long)avail.QuadPart));
      else
        code = -1;
    }
    else
      code = -1;
    if (code < 0)
    {
      sb::Roots r;
      std::string why;
      if (!sb::FindRoots(a.Game, a.Data, r, why))
      {
        Log(why);
        std::wstring root = a.Data.empty() ? game : sb::IsAbsolute(a.Data) ? sb::FullPath(a.Data) : sb::FullPath(sb::Join(game, a.Data));
        code = ReadingError("notgame", sb::ShowPath(root, game));
      }
      else
        code = build ? Build(a, r) : Check(a, r);
    }
    if (g_Log != INVALID_HANDLE_VALUE)
      CloseHandle(g_Log);
    g_Log = INVALID_HANDLE_VALUE;
    CloseHandle(lock);
    return code;
  }

  // ---------------------------------------------------------------- developer commands

  bool ListBanks(Args const& a, sb::Roots& r, std::vector<sb::AntRes>& list, std::vector<std::wstring>& files, std::vector<std::string>& log)
  {
    std::string why;
    if (!sb::FindRoots(a.Game, a.Data, r, why))
    {
      Err("notgame: " + why + "\n");
      return false;
    }
    bool sharing = false;
    if (!sb::ListAntRes(r, list, files, log, why, &sharing))
    {
      Err(std::string(sharing ? "sharing: " : "") + why + "\n");
      return false;
    }
    return true;
  }

  int DevList(Args const& a)
  {
    sb::Roots r;
    std::vector<sb::AntRes> list;
    std::vector<std::wstring> files;
    std::vector<std::string> log;
    ULONGLONG t0 = GetTickCount64();
    if (!ListBanks(a, r, list, files, log))
      return ExitError;
    ULONGLONG ms = GetTickCount64() - t0;
    Out("# name\tsha1\tsize\toriginalSize\tside\tsuperbundle\tbundle\n");
    size_t data = 0;
    unsigned long long bytes = 0;
    for (auto const& b : list)
    {
      Out(sb::Fmt("%s\t%s\t%llu\t%llu\t%s\t%s\t%s\n", b.Name.c_str(), b.Sha.Hex().c_str(), (unsigned long long)b.Size,
        (unsigned long long)b.OriginalSize, b.Patch ? "Patch" : "Data", b.Superbundle.c_str(), b.Bundle.c_str()));
      if (b.OriginalSize > sb::StubBytes)
      {
        ++data;
        bytes += b.OriginalSize;
      }
    }
    Err(sb::Fmt("root %s\n  Data side %s\n  Patch side %s\n", sb::Utf8(r.Root).c_str(),
      r.DataSide.empty() ? "(none)" : sb::Utf8(r.DataSide).c_str(), r.PatchSide.empty() ? "(none)" : sb::Utf8(r.PatchSide).c_str()));
    Err(sb::Fmt("%zu animation banks: %zu with data (%llu bytes in all), %zu stubs; %zu toc and sb files read in %llu ms; %zu log lines\n",
      list.size(), data, bytes, list.size() - data, files.size(), (unsigned long long)ms, log.size()));
    for (auto const& l : log)
      Err("  " + l + "\n");
    return ExitOk;
  }

  int DevRebuild(Args const& a)
  {
    sb::Roots r;
    std::vector<sb::AntRes> list;
    std::vector<std::wstring> files;
    std::vector<std::string> log;
    if (!ListBanks(a, r, list, files, log))
      return ExitError;
    std::string want = sb::Utf8(a.Res);
    sb::AntRes const* bank = nullptr;
    for (auto const& b : list)
      if (b.Name == want)
        bank = &b;
    if (!bank)
    {
      int found = 0;
      for (auto const& b : list)
      {
        size_t slash = b.Name.rfind('/');
        if ((slash == std::string::npos ? b.Name : b.Name.substr(slash + 1)) == want)
        {
          bank = &b;
          ++found;
        }
      }
      if (found > 1)
      {
        Err(sb::Fmt("%d animation banks end in %s: give the whole name\n", found, want.c_str()));
        return ExitError;
      }
    }
    if (!bank)
    {
      Err(sb::Fmt("no animation bank is named %s\n", want.c_str()));
      return ExitError;
    }
    cas::Catalog cat;
    std::string why;
    bool sharing = false;
    ULONGLONG t0 = GetTickCount64();
    if (!cat.Load(r, std::vector<cas::Sha1>(1, bank->Sha), why, &sharing))
    {
      Err(std::string(sharing ? "sharing: " : "") + why + "\n");
      return ExitError;
    }
    cas::Place place;
    cas::Sha1 base, delta;
    char const* how = cat.Full(bank->Sha, place) ? "stored whole" : cat.Delta(bank->Sha, base, delta) ? "a patch delta" : "not in the catalogs";
    HANDLE f = CreateFileW(a.To.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
    {
      Err(sb::Fmt("%s couldn't be made (error %lu; a file that's there isn't overwritten)\n", sb::Utf8(a.To).c_str(), GetLastError()));
      return ExitError;
    }
    std::vector<uint8_t> buf;
    buf.reserve(1u << 20);
    DWORD writeError = 0;
    auto flush = [&]() -> bool
    {
      DWORD n = 0;
      if (!buf.empty() && (!WriteFile(f, buf.data(), (DWORD)buf.size(), &n, nullptr) || n != buf.size()))
      {
        writeError = GetLastError();
        return false;
      }
      buf.clear();
      return true;
    };
    cas::Sink sink = [&](uint8_t const* p, size_t n) -> bool
    {
      while (n)
      {
        size_t take = std::min(n, buf.capacity() - buf.size());
        buf.insert(buf.end(), p, p + take);
        p += take;
        n -= take;
        if (buf.size() == buf.capacity() && !flush())
          return false;
      }
      return true;
    };
    cas::Fail fail = cas::Fail::None;
    bool ok = cas::Rebuild(cat, bank->Sha, bank->OriginalSize, sink, fail, why) && flush();
    if (ok && writeError == 0)
      ok = CloseHandle(f) != 0;
    else
      CloseHandle(f);
    ULONGLONG ms = GetTickCount64() - t0;
    if (!ok)
    {
      DeleteFileW(a.To.c_str());
      if (writeError)
        Err(sb::Fmt("%s couldn't be written (error %lu)\n", sb::Utf8(a.To).c_str(), writeError));
      else
        Err(sb::Fmt("%s couldn't be rebuilt: %s (%s)\n", bank->Name.c_str(), why.c_str(), cas::FailWord(fail)));
      return ExitError;
    }
    Err(sb::Fmt("%s: %llu bytes (%s, %s side), rebuilt in %llu ms to %s\n", bank->Name.c_str(),
      (unsigned long long)bank->OriginalSize, how, bank->Patch ? "Patch" : "Data", (unsigned long long)ms, sb::Utf8(a.To).c_str()));
    return ExitOk;
  }
}

int wmain(int argc, wchar_t** argv)
{
  // first: no Windows Error Reporting and no critical-error box for this process (it has no window, and the game may be
  // in front): an exception nothing handles (such as a page of a mapped toc / sb file that couldn't be read in) ends it
  // at once with that exception's code, which the DLL reports as no answer; its error mode is otherwise the game's
  SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  // then: very low I/O and memory priority for this whole process
  SetPriorityClass(GetCurrentProcess(), PROCESS_MODE_BACKGROUND_BEGIN);
  Args a;
  std::string why;
  if (!Parse(argc, argv, a, why))
  {
    Err("bad arguments: " + why + "\n" + Usage);
    return ExitBadArgs;
  }
  try
  {
    if (a.Command == L"build" || a.Command == L"check")
      return Reading(a);
    if (a.Command == L"dev-list")
      return DevList(a);
    return DevRebuild(a);
  }
  catch (std::bad_alloc const&)
  {
    if (!g_OutDir.empty())
      return ReadingError("memory", "out of memory");
    Err("out of memory\n");
    return ExitError;
  }
}
