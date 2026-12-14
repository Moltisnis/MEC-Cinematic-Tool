#include "GameAnims.h"
#include "GameAnimsTexts.h"
#include "../Util/Util.h"
#include <Windows.h>
#include <TlHelp32.h>
#include <Psapi.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <thread>

#pragma comment(lib, "shell32.lib")

// GAME > Pose > Game animations: the list, the helper's runs and one clip at a time (design section 6; GameAnims.h).
//
// One worker thread at a time (g_Busy) does what a session needs: the index loader (the first Touch), or a build run
// then the loader; either may then start a check run (the game's files changed since the list was made, or another
// data root), then load again. The clip reads are pose_editor's own thread (ReadClip).
//
// Locks: g_State guards the state shown (g_Pub) and the session's flags; nothing else is taken under it (CT.log is
// written after it is let go; the job's own mutex and the CT.log mask's are taken alone). pose_editor may hold its
// g_Mutex when it calls Get or StartReading: g_Mutex -> g_State -> nothing.
//
// CT.log: every line goes out through SayV, masked (MaskPaths): no full path of the PC's (the game folder, the data
// root, the tools' folder when it isn't the game folder, the account's folder) reaches CT.log from here; the UI and
// helper.log keep theirs.

namespace gaf = game_anims_format;
namespace gac = game_anims_cache;
namespace txt = game_anims_texts;

namespace game_anims
{
  // Measured 2026-11-29 (the helper's full build through a runner that starts it as this module does, game closed,
  // warm file cache): clips.bin 446,168,832 B + index.bin 1,673,136 B from the Patch data; the slowest of 13 runs
  // over both data roots, 2.753 s (the fastest 1.444 s). A first reading with nothing cached wasn't measured.
  extern const unsigned long long TestPcBytes = 447841968ull;
  extern const double TestPcSeconds = 2.753;

  namespace
  {
    const double GB = 1073741824.0;
    const DWORD PollMs = 250;
    const ULONGLONG ProgressLogMs = 10000;   // L4
    const size_t HelperLogLines = 50;        // copied into CT.log at most
    const DWORD StopWaitMs = 1000;

    unsigned long long CommitLeftNow()
    {
      MEMORYSTATUSEX m{};
      m.dwLength = sizeof(m);
      return GlobalMemoryStatusEx(&m) ? m.ullAvailPageFile : ~0ull;
    }

    unsigned long long FreeBytesNow(std::wstring const& folder)
    {
      ULARGE_INTEGER avail{}, total{}, all{};
      return GetDiskFreeSpaceExW(folder.c_str(), &avail, &total, &all) ? avail.QuadPart : ~0ull;
    }

    bool StartHelperNow(std::wstring const& exe, std::wstring const& line, std::wstring const& folder, void** process)
    {
      *process = nullptr;
      std::vector<wchar_t> buffer(line.begin(), line.end());
      buffer.push_back(0);
      STARTUPINFOW si{};
      si.cb = sizeof(si);
      PROCESS_INFORMATION pi{};
      if (!CreateProcessW(exe.c_str(), buffer.data(), nullptr, nullptr, FALSE,
        IDLE_PRIORITY_CLASS | CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, folder.c_str(), &si, &pi))
        return false;
      CloseHandle(pi.hThread);
      *process = pi.hProcess;
      return true;
    }

    std::wstring CommandLineNow()
    {
      LPCWSTR line = GetCommandLineW();
      return line ? std::wstring(line) : std::wstring();
    }
  }

  unsigned long long (*CommitLeft)() = CommitLeftNow;
  unsigned long long (*FreeBytes)(std::wstring const& folder) = FreeBytesNow;
  bool (*StartHelper)(std::wstring const& exe, std::wstring const& line, std::wstring const& folder, void** process) =
    StartHelperNow;
  std::wstring (*CommandLine)() = CommandLineNow;

  namespace
  {
    // ---------------------------------------------------------------- the module's state

    std::mutex g_State;
    State g_Pub;                            // (g_State) what Get shows
    bool g_Touched = false;                 // (g_State) the session's list was asked for
    bool g_Busy = false;                    // (g_State) a worker thread runs
    bool g_Cleaned = false;                 // (g_State) the leftover *.tmp were looked at this session
    bool g_RootKnown = false;               // (g_State) the data root was read from the command line
    std::wstring g_Root;                    // (g_State)
    RootFrom g_RootHow = RootFrom::GameFolder;
    bool g_SaidRoot = false;                // (g_State) L1 written
    std::vector<uint64_t> g_Checked;        // (g_State) the lists a check ran for this session (one each)
    bool g_StaleKnown = false;              // (g_State) the check's answer for g_StaleBuild
    uint64_t g_StaleBuild = 0;
    std::string g_StaleWhat;
    CheckFor g_StaleReason = CheckFor::Stamps;   // (g_State) why that check ran (U23's wording)
    bool g_StaleUnchecked = false;          // (g_State) ... and it couldn't run (U23a)
    HANDLE g_Process = nullptr;             // (g_State) the helper running (Stop ends it)
    std::atomic<bool> g_Cancel{ false };    // Stop: the helper is ended, no check starts by itself
    std::atomic<size_t> g_Live{ 0 };        // the live game clips' bytes
    std::atomic<bool> g_Watching{ false };  // a helper runs: OnFrame counts
    std::atomic<int> g_Frames{ 0 }, g_SlowFrames{ 0 };
    std::atomic<unsigned long long> g_DeadlineMs{ DeadlineMs };
    std::mutex g_JobMutex;
    HANDLE g_Job = nullptr;                 // (g_JobMutex) the helpers' job: never closed (it closes with the game)

    void ReleaseLive(size_t bytes)
    {
      size_t was = g_Live.load();
      for (;;)
      {
        size_t now = was >= bytes ? was - bytes : 0;
        if (g_Live.compare_exchange_weak(was, now))
          break;
      }
    }

    // The budget comes back through pose_game_clips::OnFree (a constant-initialised pointer there: set here before any
    // clip can be read)
    struct SetOnFree
    {
      SetOnFree() { pose_game_clips::OnFree = ReleaseLive; }
    } g_SetOnFree;

    std::string FmtV(char const* format, va_list a)
    {
      char buffer[1024];
      va_list b;
      va_copy(b, a);
      int n = vsnprintf(buffer, sizeof(buffer), format, b);
      va_end(b);
      if (n < 0)
        return std::string();
      if (static_cast<size_t>(n) < sizeof(buffer))
        return std::string(buffer, static_cast<size_t>(n));
      std::string s(static_cast<size_t>(n) + 1, '\0');
      va_copy(b, a);
      vsnprintf(&s[0], s.size(), format, b);
      va_end(b);
      s.resize(static_cast<size_t>(n));
      return s;
    }

    std::string Fmt(char const* format, ...)
    {
      va_list a;
      va_start(a, format);
      std::string s;
      try
      {
        s = FmtV(format, a);
      }
      catch (...)
      {
        va_end(a);
        throw;
      }
      va_end(a);
      return s;
    }

    std::wstring Wide(std::string const& s)
    {
      if (s.empty())
        return std::wstring();
      int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
      std::wstring w(n > 0 ? static_cast<size_t>(n) : 0, L'\0');
      if (n > 0)
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
      return w;
    }

    // ---------------------------------------------------------------- paths

    std::wstring Full(std::wstring const& path)
    {
      wchar_t buffer[1024];
      DWORD n = GetFullPathNameW(path.c_str(), 1024, buffer, nullptr);
      if (n == 0)
        return path;
      if (n < 1024)
        return std::wstring(buffer, n);
      std::vector<wchar_t> big(static_cast<size_t>(n) + 1);
      DWORD m = GetFullPathNameW(path.c_str(), n + 1, big.data(), nullptr);
      return m > 0 && m <= n ? std::wstring(big.data(), m) : path;
    }

    bool Slash(wchar_t c)
    {
      return c == L'\\' || c == L'/';
    }

    // No trailing backslash, but a drive's own ("C:\")
    std::wstring Trimmed(std::wstring s)
    {
      while (s.size() > 1 && Slash(s.back()) && !(s.size() == 3 && s[1] == L':'))
        s.pop_back();
      return s;
    }

    bool IsAbsolute(std::wstring const& p)
    {
      bool drive = p.size() >= 3 && ((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z')) && p[1] == L':' &&
        Slash(p[2]);
      bool unc = p.size() >= 2 && Slash(p[0]) && Slash(p[1]);
      return drive || unc;
    }

    // A path the way the helper and the stamps mean it: absolute, or relative to the game folder ("\x": on its drive)
    std::wstring Resolved(std::wstring const& p, std::wstring const& game)
    {
      if (IsAbsolute(p))
        return Trimmed(Full(p));
      if (!p.empty() && Slash(p[0]))
        return Trimmed(Full(game.size() >= 2 && game[1] == L':' ? game.substr(0, 2) + p : p));
      if (p.size() >= 2 && p[1] == L':')
        return Trimmed(Full(p));   // ("D:x": that drive's own current folder, as Windows reads it)
      return Trimmed(Full(game + L"\\" + p));
    }

    bool SamePath(std::wstring const& a, std::wstring const& b)
    {
      return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(), static_cast<int>(b.size()), TRUE) ==
        CSTR_EQUAL;
    }

    std::wstring GameFolder()
    {
      std::vector<wchar_t> buffer(MAX_PATH);
      for (;;)
      {
        DWORD n = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (n == 0)
          return Trimmed(Full(L"."));
        if (n < buffer.size())
        {
          std::wstring exe(buffer.data(), n);
          size_t cut = exe.find_last_of(L"\\/");
          return cut == std::wstring::npos ? Trimmed(Full(L".")) : Trimmed(exe.substr(0, cut == 2 ? 3 : cut));
        }
        if (buffer.size() >= 32768)
          return Trimmed(Full(L"."));
        buffer.resize(buffer.size() * 2);
      }
    }

    bool IsFile(std::wstring const& path)
    {
      DWORD a = GetFileAttributesW(path.c_str());
      return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
    }

    // ---------------------------------------------------------------- CT.log

    std::mutex g_MaskMutex;
    std::wstring g_MaskRoot;                // (g_MaskMutex) the data root, for the mask (set by PathsNow)
    std::wstring g_MaskTools;               // (g_MaskMutex) the tools' folder (the current one), for the mask (PathsNow)

    // The Windows account's folder (USERPROFILE), normalised; "" if it isn't set
    std::wstring ProfileFolder()
    {
      std::vector<wchar_t> buffer(MAX_PATH);
      for (int tries = 0; tries < 4; ++tries)
      {
        DWORD n = GetEnvironmentVariableW(L"USERPROFILE", buffer.data(), static_cast<DWORD>(buffer.size()));
        if (n == 0)
          return std::wstring();
        if (n < buffer.size())
          return Trimmed(Full(std::wstring(buffer.data(), n)));
        buffer.resize(static_cast<size_t>(n) + 1);
      }
      return std::wstring();
    }

    enum class LogAs { Line, Warning };

    // Every CT.log line of this module goes out here, and only here: formatted, masked (MaskPaths: the game folder,
    // the data root, a list's other data root when listRoot is given, the tools' folder, the account's folder), then
    // handed to util::log as "%s" (a path's '%' is never read as a format). Never throws: out of memory writes the
    // format alone, which holds no path.
    void SayV(LogAs as, std::wstring const* listRoot, char const* format, va_list a)
    {
      std::string text;
      bool made = false;
      try
      {
        text = FmtV(format, a);
        std::wstring root, tools;
        {
          std::lock_guard<std::mutex> lock(g_MaskMutex);
          root = g_MaskRoot;
          tools = g_MaskTools;
        }
        text = MaskPaths(text, MasksFor(GameFolder(), root, listRoot ? *listRoot : std::wstring(), ProfileFolder(),
          tools));
        made = true;
      }
      catch (...)
      {
      }
      try
      {
        char const* line = made ? text.c_str() : format;
        if (as == LogAs::Warning)
          util::log::Warning("%s", line);
        else
          util::log::Write("%s", line);
      }
      catch (...)
      {
      }
    }

    void Say(char const* format, ...)
    {
      va_list a;
      va_start(a, format);
      SayV(LogAs::Line, nullptr, format, a);
      va_end(a);
    }

    void Warn(char const* format, ...)
    {
      va_list a;
      va_start(a, format);
      SayV(LogAs::Warning, nullptr, format, a);
      va_end(a);
    }

    // L2: the list's own data root masked too (its stamps' paths lie under it when it isn't this one)
    void SayForList(std::wstring const& listRoot, char const* format, ...)
    {
      va_list a;
      va_start(a, format);
      SayV(LogAs::Line, &listRoot, format, a);
      va_end(a);
    }

    struct Paths
    {
      std::wstring Game;                    // the game exe's folder
      std::wstring Folder;                  // Cinematic Tools\GameAnimations (full path)
      std::wstring Exe;                     // ... \GameAnimsHelper.exe
      std::wstring Root;                    // the data root
      std::wstring Data;                    // --data: "" for the game folder, else the root
      RootFrom How = RootFrom::GameFolder;
    };

    Paths PathsNow()
    {
      Paths p;
      p.Game = GameFolder();
      p.Folder = Trimmed(Full(L"Cinematic Tools\\GameAnimations"));
      std::wstring tools = Trimmed(Full(L"."));   // (the folder p.Folder was made full from: CT.log's mask)
      p.Exe = p.Folder + L"\\GameAnimsHelper.exe";
      bool known;
      {
        std::lock_guard<std::mutex> lock(g_State);
        known = g_RootKnown;
        if (known)
        {
          p.Root = g_Root;
          p.How = g_RootHow;
        }
      }
      if (!known)
      {
        std::wstring line = CommandLine ? CommandLine() : std::wstring();
        p.How = DataRootOf(line, p.Game, p.Root);
        std::lock_guard<std::mutex> lock(g_State);
        g_RootKnown = true;
        g_Root = p.Root;
        g_RootHow = p.How;
        g_Pub.DataRoot = p.Root;
        g_Pub.DataRootFromCommandLine = p.How == RootFrom::CommandLine;
      }
      p.Data = p.How == RootFrom::CommandLine ? p.Root : std::wstring();
      {
        std::lock_guard<std::mutex> lock(g_MaskMutex);
        g_MaskRoot = p.Root;
        g_MaskTools = tools;
      }
      return p;
    }

    // ---------------------------------------------------------------- small files

    // A small file, its first `most` bytes at most; capped: the file is longer, so the text ends at `most` (inside a
    // line, maybe inside a path: the callers leave that line out)
    bool ReadText(std::wstring const& path, std::string& text, size_t most, bool& capped)
    {
      text.clear();
      capped = false;
      HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (f == INVALID_HANDLE_VALUE)
        return false;
      LARGE_INTEGER size{};
      bool ok = GetFileSizeEx(f, &size) != 0 && size.QuadPart >= 0;
      capped = ok && static_cast<unsigned long long>(size.QuadPart) > most;
      size_t want = ok ? (capped ? most : static_cast<size_t>(size.QuadPart)) : 0;
      if (ok && want > 0)
      {
        try
        {
          text.resize(want);
        }
        catch (...)
        {
          CloseHandle(f);   // (out of memory: the handle isn't left open)
          throw;
        }
        DWORD got = 0;
        ok = ReadFile(f, &text[0], static_cast<DWORD>(want), &got, nullptr) != 0;
        text.resize(ok ? got : 0);
      }
      CloseHandle(f);
      return ok;
    }

    // progress.txt, with no allocation (read every PollMs while the helper runs)
    bool ReadProgress(std::wstring const& path, ProgressLine& p)
    {
      HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (f == INVALID_HANDLE_VALUE)
        return false;
      char line[256];
      DWORD got = 0;
      bool ok = ReadFile(f, line, sizeof(line) - 1, &got, nullptr) != 0;
      CloseHandle(f);
      return ok && ParseProgress(line, got, p);
    }

    bool WriteFileWhole(std::wstring const& path, std::string const& bytes)
    {
      HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (f == INVALID_HANDLE_VALUE)
        return false;
      DWORD wrote = 0;
      bool ok = bytes.empty() || (WriteFile(f, bytes.data(), static_cast<DWORD>(bytes.size()), &wrote, nullptr) &&
        wrote == bytes.size());
      ok = CloseHandle(f) && ok;
      if (!ok)
        DeleteFileW(path.c_str());
      return ok;
    }

    // A helper holds helper.lock (opened with no sharing, deleted when it ends): another reading is running
    bool LockHeld(std::wstring const& folder)
    {
      HANDLE h = CreateFileW((folder + L"\\helper.lock").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
      if (h != INVALID_HANDLE_VALUE)
      {
        CloseHandle(h);
        return false;
      }
      DWORD e = GetLastError();
      return e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION;
    }

    bool EndsWithTmp(wchar_t const* name)
    {
      size_t n = wcslen(name);
      return n >= 4 && CompareStringOrdinal(name + n - 4, 4, L".tmp", 4, TRUE) == CSTR_EQUAL;
    }

    // Once a session, when no helper runs: what a game that ended while one ran left (index.tmp, clips.tmp, ...)
    void CleanLeftovers(std::wstring const& folder)
    {
      {
        std::lock_guard<std::mutex> lock(g_State);
        if (g_Cleaned)
          return;
        g_Cleaned = true;
      }
      if (LockHeld(folder))
        return;
      int deleted = 0;
      WIN32_FIND_DATAW found;
      HANDLE h = FindFirstFileW((folder + L"\\*.tmp").c_str(), &found);
      if (h != INVALID_HANDLE_VALUE)
      {
        try
        {
          do
            if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && EndsWithTmp(found.cFileName) &&
              DeleteFileW((folder + L"\\" + found.cFileName).c_str()))
              ++deleted;
          while (FindNextFileW(h, &found));
        }
        catch (...)
        {
          FindClose(h);   // (out of memory: the search isn't left open)
          throw;
        }
        FindClose(h);
      }
      if (deleted)
        Say("Game animations: %d file%s left by an earlier reading deleted (*.tmp)", deleted, deleted == 1 ? "" : "s");
    }

    // ---------------------------------------------------------------- the helper's process

    HANDLE TheJob(DWORD& error)
    {
      std::lock_guard<std::mutex> lock(g_JobMutex);
      if (!g_Job)
      {
        HANDLE job = CreateJobObjectW(nullptr, nullptr);
        if (!job)
        {
          error = GetLastError();
          return nullptr;
        }
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        limits.ProcessMemoryLimit = static_cast<SIZE_T>(HelperMemoryLimit);
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        {
          error = GetLastError();
          CloseHandle(job);
          return nullptr;
        }
        g_Job = job;
      }
      return g_Job;
    }

    // Every thread of a process started suspended (the default StartHelper's has one)
    bool ResumeThreadsOf(HANDLE process, DWORD& error)
    {
      DWORD pid = GetProcessId(process);
      error = ERROR_NOT_FOUND;
      if (!pid)
      {
        error = GetLastError();
        return false;
      }
      HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
      if (snap == INVALID_HANDLE_VALUE)
      {
        error = GetLastError();
        return false;
      }
      int resumed = 0;
      THREADENTRY32 te;
      te.dwSize = sizeof(te);
      if (Thread32First(snap, &te))
        do
        {
          if (te.th32OwnerProcessID == pid)
          {
            HANDLE t = OpenThread(THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
            if (t)
            {
              if (ResumeThread(t) != static_cast<DWORD>(-1))
                ++resumed;
              else
                error = GetLastError();
              CloseHandle(t);
            }
            else
              error = GetLastError();
          }
          te.dwSize = sizeof(te);
        } while (Thread32Next(snap, &te));
      CloseHandle(snap);
      return resumed > 0;
    }

    // The helper ended on every way out: terminated if it still runs, its handle let go of by Stop and closed
    struct HelperGuard
    {
      HANDLE Process = nullptr;
      explicit HelperGuard(HANDLE p) : Process(p) {}
      HelperGuard(HelperGuard const&) = delete;
      HelperGuard& operator=(HelperGuard const&) = delete;
      void Close()
      {
        if (!Process)
          return;
        if (WaitForSingleObject(Process, 0) == WAIT_TIMEOUT)
        {
          TerminateProcess(Process, 1);
          WaitForSingleObject(Process, 5000);
        }
        try
        {
          std::lock_guard<std::mutex> lock(g_State);
          if (g_Process == Process)
            g_Process = nullptr;
        }
        catch (...)
        {
          g_Process = nullptr;   // (the lock itself failed: no Stop can be using it then)
        }
        CloseHandle(Process);
        Process = nullptr;
      }
      ~HelperGuard()
      {
        Close();
      }
    };

    // ---------------------------------------------------------------- a run's outcome, for the loader

    struct Pending
    {
      enum Kind { Start, Build, Check };
      Kind From = Start;
      game_anims::Now Now = game_anims::Now::Ready;
      Why Failure = Why::None;
      std::string Message;
      bool CanRetry = false;
      int SharingFailed = 0, Banks = 0;
      std::string ByHand;
      double LeftGB = 0, NeedGB = 0, FreeGB = 0;
      bool CheckDone = false;               // a check run ended (answered or not)
      bool Stale = false;                   // ... and the list is stale (StaleWhat: U23's %s)
      std::string StaleWhat;
      bool Unchecked = false;               // ... because the check couldn't run (StaleWhat: U23a)
      CheckFor Reason = CheckFor::Stamps;   // a check: why it runs (U23's and U23a's wording)
    };

    // A run that can't go on: a build's Failed state, or a check's "couldn't run" (U23a)
    void Refuse(Pending& p, Why why, std::string const& message, std::string const& checkWhy, bool retry)
    {
      if (p.From == Pending::Check)
      {
        p.CheckDone = true;
        p.Stale = true;
        p.Unchecked = true;
        p.StaleWhat = txt::CheckCouldNotRun(checkWhy, p.Reason);
        return;
      }
      p.Now = game_anims::Now::Failed;
      p.Failure = why;
      p.Message = message;
      p.CanRetry = retry;
    }

    bool IsFileName(std::string const& s)
    {
      return !s.empty() && s.find_first_of("\\/: ") == std::string::npos && s.find('.') != std::string::npos;
    }

    unsigned long long Number(std::string const& s, bool& ok)
    {
      unsigned long long v = 0;
      ok = !s.empty() && s.size() <= 19;
      for (char c : s)
        if (c >= '0' && c <= '9')
          v = v * 10 + static_cast<unsigned>(c - '0');
        else
          ok = false;
      return ok ? v : 0;
    }

    // An "error <word> <text>" answer
    void ApplyError(Pending& p, HelperResult const& r, Paths const& paths, int banksSeen)
    {
      std::string const& t = r.Text;
      if (r.Word == "notgame")
        Refuse(p, Why::Generic, txt::NotGame(t), txt::NotGame(t), false);
      else if (r.Word == "disk")
      {
        std::string first = t.substr(0, t.find(' '));
        std::string message = IsFileName(first) ? txt::CouldNotWrite(first) : t;
        Refuse(p, Why::Generic, message, message, true);
      }
      else if (r.Word == "nodisk")
      {
        bool ok = false;
        unsigned long long bytes = Number(t.substr(0, t.find(' ')), ok);
        p.FreeGB = ok ? bytes / GB : 0.0;
        Refuse(p, Why::LowDisk, VolumeOf(paths.Folder), Fmt("%s has %.1f GB free, under the 1.2 GB a reading needs",
          VolumeOf(paths.Folder).c_str(), txt::Down(p.FreeGB, 1)), true);
      }
      else if (r.Word == "memory")
        Refuse(p, Why::Generic, txt::HelperOutOfMemory(), txt::HelperOutOfMemory(), true);
      else if (r.Word == "lock")
      {
        // (U14d when another reading holds it; the helper's own words when helper.lock couldn't be made at all)
        bool another = t.empty() || t.compare(0, 15, "another reading") == 0;
        std::string message = another ? txt::AnotherReading() : t;
        Refuse(p, Why::Generic, message, message, true);
      }
      else if (r.Word == "nobanks")
        Refuse(p, Why::Generic, txt::NoBanks(t), txt::NoBanks(t), true);
      else if (r.Word == "sharing")
      {
        if (p.From == Pending::Check)
          Refuse(p, Why::Sharing, "", "Windows refused the game's files while the game runs", true);
        else if (banksSeen > 0)
        {
          Refuse(p, Why::Sharing, "", "", true);
          p.SharingFailed = p.Banks = banksSeen;
        }
        else
          Refuse(p, Why::Generic, txt::NoBanks(t), txt::NoBanks(t), true);   // (how many isn't known: U14e)
      }
      else
      {
        std::string message = t.empty() ? r.Word : t;   // internal, or a word this DLL doesn't know
        Refuse(p, Why::Generic, message, message, true);
      }
    }

    int DataBanks(std::shared_ptr<Index const> const& list, int* failed)
    {
      int n = 0, bad = 0;
      if (list)
        for (uint32_t i = 0; i < list->File.BankCount(); ++i)
        {
          uint8_t status = list->File.Bank(i).Status;
          n += status == 0 || status == 1;
          bad += status == 1;
        }
      if (failed)
        *failed = bad;
      return n;
    }

    // helper.log's warning lines (those naming a failure), at most HelperLogLines, into CT.log (masked, as every line:
    // helper.log itself keeps its full paths). Over 4 MB only its first 4 MB are looked at, and the line cut there is
    // left out: a path cut inside it no longer matches its mask, so its part before the cut would reach CT.log
    void CopyHelperLog(std::wstring const& folder)
    {
      std::string text;
      bool capped = false;
      if (!ReadText(folder + L"\\helper.log", text, 4u << 20, capped))
        return;
      if (capped)
      {
        size_t last = text.rfind('\n');
        text.resize(last == std::string::npos ? 0 : last + 1);
      }
      static char const* const words[] = { "warning", "fail", "error", "couldn't", "can't", "skipped", "duplicate",
        "refused" };
      size_t copied = 0, more = 0, at = 0;
      while (at < text.size())
      {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
          end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
          line.pop_back();
        std::string lower = line;
        for (char& c : lower)
          if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c + 32);
        bool warning = false;
        for (char const* w : words)
          warning = warning || lower.find(w) != std::string::npos;
        if (!warning)
          continue;
        if (copied < HelperLogLines)
        {
          Say("Game animations: helper.log: %s", line.c_str());
          ++copied;
        }
        else
          ++more;
      }
      if (more)
        Say("Game animations: helper.log has %u more such lines (Cinematic Tools\\GameAnimations\\helper.log)",
          static_cast<unsigned>(more));
    }

    void Publish(ProgressLine const& pl)
    {
      try
      {
        std::lock_guard<std::mutex> lock(g_State);
        Progress& r = g_Pub.Running;
        r.Done = pl.Done;
        r.Total = pl.Total;
        r.Bank = pl.Bank;
        r.Banks = pl.Banks;
        r.Clips = pl.Clips;
        r.MB = pl.MB;
        if (r.BankName != pl.Name)
          r.BankName = pl.Name;
      }
      catch (...)
      {
      }
    }

    // ---------------------------------------------------------------- the helper runner (build or check)

    void RunHelper(bool build, Paths const& paths, Pending& p)
    {
      p.From = build ? Pending::Build : Pending::Check;
      char const* kind = build ? "build" : "check";
      // Gates
      if (!IsFile(paths.Exe))
      {
        Refuse(p, Why::NoHelper, "", "Cinematic Tools\\GameAnimations\\GameAnimsHelper.exe isn't there", true);
        Warn("Game animations: GameAnimsHelper.exe isn't in Cinematic Tools\\GameAnimations: no %s run", kind);
        return;
      }
      unsigned long long left = CommitLeft ? CommitLeft() : ~0ull;
      if (left < StartFloor)
      {
        p.LeftGB = left / GB;
        p.NeedGB = StartFloor / GB;
        Refuse(p, Why::LowMemory, "", Fmt("Windows had %.2f GB of memory left to give, under the %.2f GB a reading needs",
          txt::Down(p.LeftGB, 2), txt::Down(p.NeedGB, 2)), true);
        Warn("Game animations: GameAnimsHelper.exe not started (%s): Windows' memory left to give %.2f GB, under %.2f GB",
          kind, txt::Down(p.LeftGB, 2), txt::Down(p.NeedGB, 2));
        return;
      }
      unsigned long long freeBytes = FreeBytes ? FreeBytes(paths.Folder) : ~0ull;
      bool volumeKnown = false;
      std::string volume = VolumeOf(paths.Folder, &volumeKnown);   // (the UI's U18; CT.log has VolumeForLog's)
      if (build && freeBytes < DiskFloor)
      {
        p.FreeGB = freeBytes / GB;
        Refuse(p, Why::LowDisk, volume, "", true);
        Warn("Game animations: GameAnimsHelper.exe not started (build): %s has %.1f GB free, under 1.2 GB",
          VolumeForLog(volume, volumeKnown).c_str(), txt::Down(p.FreeGB, 1));
        return;
      }
      if (LockHeld(paths.Folder))
      {
        Refuse(p, Why::Generic, txt::AnotherReading(), txt::AnotherReading(), true);
        Warn("Game animations: GameAnimsHelper.exe not started (%s): another reading holds helper.lock", kind);
        return;
      }
      if (g_Cancel)
      {
        if (build)
          p.Now = game_anims::Now::Stopped;
        else
          Refuse(p, Why::Generic, "", "it was stopped", true);
        return;
      }
      // An earlier run's answer is never read as this one's, nor its log (a helper that ends before it makes its own
      // helper.log, as on "error lock" with exit 3, would leave the old one's warnings to be copied as this run's)
      std::wstring resultPath = paths.Folder + L"\\result.txt", progressPath = paths.Folder + L"\\progress.txt";
      DeleteFileW(resultPath.c_str());
      DeleteFileW(progressPath.c_str());
      DeleteFileW((paths.Folder + L"\\helper.log").c_str());
      std::wstring line = Quote(paths.Exe) + L" " + HelperArgs(build, paths.Game, paths.Data, paths.Folder, false);
      void* raw = nullptr;
      SetLastError(0);
      bool started = StartHelper && StartHelper(paths.Exe, line, paths.Folder, &raw);
      DWORD startError = GetLastError();
      if (!started || !raw)
      {
        if (raw)
          CloseHandle(static_cast<HANDLE>(raw));
        Refuse(p, Why::Generic, txt::NotStarted(startError), txt::NotStarted(startError), true);
        Warn("Game animations: GameAnimsHelper.exe couldn't be started (%s): error %lu", kind, startError);
        return;
      }
      HANDLE process = static_cast<HANDLE>(raw);
      HelperGuard guard(process);
      DWORD jobError = 0;
      HANDLE job = TheJob(jobError);
      if (!job || !AssignProcessToJobObject(job, process))
      {
        DWORD e = job ? GetLastError() : jobError;
        guard.Close();
        Refuse(p, Why::Generic, txt::NotStarted(e), txt::NotStarted(e), true);
        Warn("Game animations: GameAnimsHelper.exe ended before it ran: its job (kill on close, 256 MB) couldn't be set "
          "(error %lu)", e);
        return;
      }
      {
        std::lock_guard<std::mutex> lock(g_State);
        g_Process = process;
      }
      if (g_Cancel)
      {
        guard.Close();
        if (build)
          p.Now = game_anims::Now::Stopped;
        else
          Refuse(p, Why::Generic, "", "it was stopped", true);
        return;
      }
      DWORD resumeError = 0;
      if (!ResumeThreadsOf(process, resumeError))
      {
        guard.Close();
        Refuse(p, Why::Generic, txt::NotStarted(resumeError), txt::NotStarted(resumeError), true);
        Warn("Game animations: GameAnimsHelper.exe couldn't be resumed (error %lu)", resumeError);
        return;
      }
      ULONGLONG began = GetTickCount64(), saidAt = began;
      g_Frames = 0;
      g_SlowFrames = 0;
      g_Watching = true;
      // L3
      std::string freeText = freeBytes == ~0ull ? std::string("not known") : Fmt("%.1f GB", txt::Down(freeBytes / GB, 1));
      std::string leftText = left == ~0ull ? std::string("not known") : Fmt("%.2f GB", txt::Down(left / GB, 2));
      Say("Game animations: GameAnimsHelper.exe started (%s) at idle priority, background I/O, memory limit 256 MB; "
        "Windows' memory left to give %s; free on %s %s", kind, leftText.c_str(),
        VolumeForLog(volume, volumeKnown).c_str(), freeText.c_str());
      // Watched until it ends (nothing in this loop allocates but a bank's name when it changes, and L4's line every
      // 10 s, which SayV makes and masks without ever throwing)
      bool cancelled = false, late = false, low = false;
      unsigned long long lowLeft = 0, deadline = g_DeadlineMs.load();
      ProgressLine pl;
      int banksSeen = 0;
      for (;;)
      {
        DWORD w = WaitForSingleObject(process, PollMs);
        if (w != WAIT_TIMEOUT)
          break;
        ULONGLONG now = GetTickCount64();
        unsigned long long nowLeft = CommitLeft ? CommitLeft() : ~0ull;
        if (g_Cancel)
          cancelled = true;
        else if (nowLeft < RunFloor)
        {
          low = true;
          lowLeft = nowLeft;
        }
        else if (now - began > deadline)
          late = true;
        if (cancelled || low || late)
        {
          TerminateProcess(process, 1);
          WaitForSingleObject(process, 5000);
          break;
        }
        if (ReadProgress(progressPath, pl))
        {
          banksSeen = pl.Banks;
          Publish(pl);
        }
        if (now - saidAt >= ProgressLogMs)
        {
          saidAt = now;
          int frames = g_Frames.exchange(0), slow = g_SlowFrames.exchange(0);
          Say("Game animations: reading: bank %d of %d (%s), %d clips, %d MB written; game frames over 50 ms in the last "
            "10 s: %d of %d", pl.Bank, pl.Banks, pl.Name[0] ? pl.Name : "-", pl.Clips, pl.MB, slow, frames);
        }
      }
      g_Watching = false;
      if (g_Cancel)
        cancelled = true;
      DWORD code = 0;
      if (!GetExitCodeProcess(process, &code))
        code = 0xFFFFFFFFu;
      PROCESS_MEMORY_COUNTERS memory{};
      memory.cb = sizeof(memory);
      bool measured = K32GetProcessMemoryInfo(process, &memory, sizeof(memory)) != 0;
      guard.Close();
      double seconds = (GetTickCount64() - began) / 1000.0;
      if (ReadProgress(progressPath, pl))
      {
        banksSeen = pl.Banks;
        Publish(pl);
      }
      // Its answer
      HelperResult r;
      bool answered = false;
      if (!cancelled && !late && !low)
      {
        // (over 64 KB with no line end in its first 64 KB: no answer, its one line cut where a path may be; with one,
        // the first line is whole and the answer)
        std::string text;
        bool capped = false;
        answered = ReadText(resultPath, text, 64u << 10, capped) && (!capped || text.find('\n') != std::string::npos) &&
          ParseResult(text, r);
      }
      std::string said;
      if (cancelled)
      {
        said = "no answer: stopped";
        if (build)
          p.Now = game_anims::Now::Stopped;
        else
          Refuse(p, Why::Generic, "", "it was stopped", true);
      }
      else if (late)
      {
        said = "no answer: over the deadline";
        Refuse(p, Why::Generic, txt::TooLong(), txt::TooLong(), true);
      }
      else if (low)
      {
        p.LeftGB = lowLeft / GB;
        said = Fmt("no answer: Windows' memory left to give fell to %.2f GB", txt::Down(p.LeftGB, 2));
        Refuse(p, Why::Generic, txt::StoppedLowMemory(p.LeftGB), txt::StoppedLowMemory(p.LeftGB), true);
      }
      else if (!answered)
      {
        said = "no answer";
        std::string message = code == 3 ? txt::AnotherReading() : (code == 0xC0000017u || code == 0xC000012Du ?
          txt::HelperOutOfMemory() : txt::NoAnswer(code));
        Refuse(p, Why::Generic, message, message, true);
      }
      else
      {
        said = r.Line;
        std::shared_ptr<Index const> before;
        {
          std::lock_guard<std::mutex> lock(g_State);
          before = g_Pub.List;
        }
        switch (r.What)
        {
        case HelperResult::Ok:
          if (build)
          {
            p.Now = game_anims::Now::Ready;
            p.SharingFailed = r.BanksSharing;
            p.Banks = r.BanksRead + r.BanksFailed;
          }
          else
            Refuse(p, Why::Generic, "", "its answer wasn't a check's (" + r.Line + ")", true);
          break;
        case HelperResult::Kept:
          if (build)
          {
            int failedBefore = 0, banks = DataBanks(before, &failedBefore);
            int fewer = r.BanksFailed - failedBefore;
            if (fewer <= 0)
              fewer = r.BanksFailed;
            Refuse(p, Why::Generic, txt::ListKept(fewer, r.BanksFailed, r.BanksSharing), "", true);
            p.SharingFailed = r.BanksSharing;
            p.Banks = banksSeen > 0 ? banksSeen : banks;
          }
          else
            Refuse(p, Why::Generic, "", "its answer wasn't a check's (" + r.Line + ")", true);
          break;
        case HelperResult::Error:
        {
          int banks = banksSeen > 0 ? banksSeen : DataBanks(before, nullptr);
          ApplyError(p, r, paths, banks);
          break;
        }
        case HelperResult::Same:
        case HelperResult::Changed:
          if (build)
          {
            std::string message = "GameAnimsHelper.exe answered a check's answer (" + r.Line + ")";
            Refuse(p, Why::Generic, message, message, true);
          }
          else
          {
            p.CheckDone = true;
            p.Stale = r.What == HelperResult::Changed;
            p.Unchecked = false;
            if (p.Stale)
              p.StaleWhat = txt::ChangedBanks(r.ChangedCount, r.Names);
          }
          break;
        case HelperResult::Unknown:
          break;
        }
      }
      // L5 (the helper's answer line masked as every line: it can hold the game folder, the root or a file's path),
      // then the helper's own warnings
      Say("Game animations: done in %.1f s: %s; helper peak commit %d MB, peak working set %d MB; exit code %lu", seconds,
        said.c_str(), measured ? static_cast<int>(memory.PeakPagefileUsage >> 20) : -1,
        measured ? static_cast<int>(memory.PeakWorkingSetSize >> 20) : -1, code);
      CopyHelperLog(paths.Folder);
      // Banks Windows refused while the game runs: a .cmd to read them with the game closed (U16)
      if (build && (p.SharingFailed > 0 || (p.Now == game_anims::Now::Failed && p.Failure == Why::Sharing)))
      {
        std::string command, bytes = ByHandFile(paths.Exe, paths.Game, paths.Data, paths.Folder, &command);
        std::wstring cmd = paths.Folder + L"\\" + ByHandName;
        if (WriteFileWhole(cmd, bytes))
        {
          p.ByHand = command;
          Say("Game animations: %d of %d banks refused while the game runs: wrote Cinematic Tools\\GameAnimations\\Read "
            "with the game closed.cmd", p.SharingFailed, p.Banks);
        }
        else
        {
          DWORD e = GetLastError();
          Warn("Game animations: Cinematic Tools\\GameAnimations\\Read with the game closed.cmd couldn't be written "
            "(error %lu)", e);
        }
      }
    }

    // ---------------------------------------------------------------- the index loader

    bool DecoderReads(uint32_t version, uint32_t codec)
    {
      if (version >= 1)
        return codec == gaf::CodecRaw || codec == gaf::CodecDct || codec == gaf::CodecVbr || codec == gaf::CodecFram;
      return false;
    }

    std::string MadeAt(uint64_t at)
    {
      FILETIME utc, local;
      utc.dwLowDateTime = static_cast<DWORD>(at);
      utc.dwHighDateTime = static_cast<DWORD>(at >> 32);
      SYSTEMTIME t;
      if (!at || !FileTimeToLocalFileTime(&utc, &local) || !FileTimeToSystemTime(&local, &t))
        return "at a time not known";
      return Fmt("%04u-%02u-%02u %02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
    }

    bool StampSame(std::wstring const& path, uint64_t size, uint64_t lastWrite)
    {
      HANDLE f = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (f == INVALID_HANDLE_VALUE)
        return false;   // (missing: changed)
      FILE_BASIC_INFO basic{};
      FILE_STANDARD_INFO standard{};
      bool ok = GetFileInformationByHandleEx(f, FileBasicInfo, &basic, sizeof(basic)) &&
        GetFileInformationByHandleEx(f, FileStandardInfo, &standard, sizeof(standard));
      CloseHandle(f);
      return ok && static_cast<uint64_t>(standard.EndOfFile.QuadPart) == size &&
        static_cast<uint64_t>(basic.LastWriteTime.QuadPart) == lastWrite;
    }

    // L1's parenthesis (RootWhere says where the root is, with no path)
    char const* RootHowText(RootFrom how)
    {
      switch (how)
      {
      case RootFrom::CommandLine: return "from -dataPath on the game's command line";
      case RootFrom::NoValue: return "-dataPath had no value";
      default: return "no -dataPath on its command line";
      }
    }

    // The CT.log line of a check run starting, by its reason (U8's)
    char const* CheckingLog(CheckFor reason)
    {
      switch (reason)
      {
      case CheckFor::Root:
        return "Game animations: the game was started with another data root than the list's: checking its banks";
      case CheckFor::Both:
        return "Game animations: the game's files changed since the list was made, and the game was started with "
          "another data root than the list's: checking its banks";
      default:
        return "Game animations: the game's files changed since the list was made: checking its banks";
      }
    }

    void LoadList(Pending const& p, Paths const& paths, bool& checkDue, CheckFor& reason)
    {
      checkDue = false;
      reason = CheckFor::Stamps;
      ULONGLONG t0 = GetTickCount64();
      CleanLeftovers(paths.Folder);
      auto idx = std::make_shared<Index>();
      idx->Folder = paths.Folder;
      std::string why;
      gac::Outcome o;
      bool loaded = idx->File.Load(paths.Folder + L"\\index.bin", why, o);
      bool missing = !loaded && o.Code == gac::Fault::Missing;
      Why bad = Why::None;
      if (!loaded && !missing)
        bad = o.Code == gac::Fault::OtherFormat ? Why::OtherFormat : Why::Damaged;
      gaf::ClipsHeader clips{};
      if (loaded && !gac::CheckClips(paths.Folder + L"\\clips.bin", idx->File.Header(), clips, why, o))
      {
        loaded = false;
        bad = o.Code == gac::Fault::OtherFormat ? Why::OtherFormat : Why::Damaged;
      }
      // What the list holds, and whether the game's files it was made from are as they were
      std::vector<std::string> changed;
      bool rootDiffers = false;
      std::wstring listRoot;                // the list's data root, resolved (the game folder when it names none)
      uint32_t older = 0, stamps = 0;
      size_t lowerBytes = 0;
      if (loaded)
      {
        gaf::IndexHeader const& h = idx->File.Header();
        idx->BuildId = h.BuildId;
        uint32_t rows = idx->File.RowCount();
        idx->Lower.resize(rows);
        for (uint32_t i = 0; i < rows; ++i)
        {
          std::string s = idx->File.Str(idx->File.Row(i).Name);
          for (char& c : s)
            if (c >= 'A' && c <= 'Z')
              c = static_cast<char>(c + 32);
          lowerBytes += s.capacity() + sizeof(std::string);
          idx->Lower[i] = std::move(s);
        }
        stamps = idx->File.StampCount();
        for (uint32_t i = 0; i < stamps; ++i)
        {
          gaf::StampRec const& s = idx->File.Stamp(i);
          std::string rel = idx->File.Str(s.Path);
          std::wstring w = Wide(rel);
          std::wstring path = IsAbsolute(w) ? w : paths.Game + L"\\" + w;
          if (!StampSame(path, s.Size, s.LastWrite))
            changed.push_back(rel);
        }
        std::wstring named = Wide(idx->File.Str(h.DataRoot));
        listRoot = named.empty() ? paths.Game : Resolved(named, paths.Game);
        rootDiffers = !SamePath(listRoot, paths.Root);
        if (h.DecoderVersion < gaf::DecoderVersion)
          for (uint32_t i = 0; i < rows; ++i)
          {
            uint32_t codec = idx->File.Row(i).Codec;
            older += DecoderReads(gaf::DecoderVersion, codec) && !DecoderReads(h.DecoderVersion, codec);
          }
      }
      // Published
      bool sayRoot = false;
      {
        std::lock_guard<std::mutex> lock(g_State);
        State& s = g_Pub;
        sayRoot = !g_SaidRoot;
        g_SaidRoot = true;
        s.List = loaded ? std::shared_ptr<Index const>(idx) : nullptr;
        s.Running = Progress();
        if (p.From == Pending::Build)
        {
          s.SharingFailed = p.SharingFailed;
          s.Banks = p.Banks;
          s.ByHandCommand = p.ByHand;
          s.LeftGB = p.LeftGB;
          s.NeedGB = p.NeedGB;
          s.FreeGB = p.FreeGB;
        }
        bool runFailed = p.From == Pending::Build && p.Now != game_anims::Now::Ready;
        if (runFailed && (loaded || missing || p.Now == game_anims::Now::Failed))
        {
          // The run's own outcome (the list made before, if any, stays)
          s.Now = p.Now;
          s.Failure = p.Failure;
          s.Message = p.Message;
          s.CanRetry = p.CanRetry;
        }
        else if (loaded)
        {
          s.Now = game_anims::Now::Ready;
          s.Failure = Why::None;
          s.Message.clear();
          s.CanRetry = false;
        }
        else if (missing && p.From != Pending::Build)
        {
          s.Now = game_anims::Now::None;
          s.Failure = Why::None;
          s.Message.clear();
          s.CanRetry = false;
        }
        else
        {
          s.Now = game_anims::Now::Failed;
          s.Failure = bad == Why::None ? Why::Damaged : bad;
          s.Message = why;
          s.CanRetry = true;
        }
        if (loaded && p.From == Pending::Check && p.CheckDone)
        {
          g_StaleKnown = p.Stale;
          g_StaleBuild = idx->BuildId;
          g_StaleWhat = p.StaleWhat;
          g_StaleReason = p.Reason;
          g_StaleUnchecked = p.Stale && p.Unchecked;
        }
        s.Stale = loaded && g_StaleKnown && g_StaleBuild == idx->BuildId;
        s.StaleWhat = s.Stale ? g_StaleWhat : std::string();
        s.StaleReason = s.Stale ? g_StaleReason : CheckFor::Stamps;
        s.StaleUnchecked = s.Stale && g_StaleUnchecked;
        s.OlderDecoderClips = loaded ? older : 0;
        // (not after a build that didn't end with a list of its own: its failure stays shown, and Try again reads)
        if (loaded && (!changed.empty() || rootDiffers) && p.From != Pending::Check && !runFailed && !g_Cancel &&
          std::find(g_Checked.begin(), g_Checked.end(), idx->BuildId) == g_Checked.end())
        {
          g_Checked.push_back(idx->BuildId);
          checkDue = true;
          reason = changed.empty() ? CheckFor::Root : (rootDiffers ? CheckFor::Both : CheckFor::Stamps);
          s.Now = game_anims::Now::Checking;
          s.CheckReason = reason;
        }
      }
      // L1 (once a session: where the root is, never its path), then L2 or why not
      if (sayRoot)
      {
        std::string list = loaded ? Fmt("made %s by the tools %s, decoder %u", MadeAt(idx->File.Header().MadeAt).c_str(),
          *idx->File.Str(idx->File.Header().ToolsVersion) ? idx->File.Str(idx->File.Header().ToolsVersion) : "(no version)",
          idx->File.Header().DecoderVersion) : std::string(missing ? "none yet" : "not usable");
        Say("Game animations: data root %s (%s); list %s", RootWhere(paths.Root, paths.Game).c_str(),
          RootHowText(paths.How), list.c_str());
      }
      if (!loaded)
      {
        if (!missing)
          Warn("Game animations: the list in Cinematic Tools\\GameAnimations couldn't be used: %s%s%s", why.c_str(),
            o.Detail.empty() ? "" : " - ", o.Detail.c_str());
        return;
      }
      unsigned raw = 0, dct = 0, vbr = 0, fram = 0, curves = 0, additive = 0, noData = 0, bankFailed = 0, checks = 0;
      for (uint32_t i = 0; i < idx->File.RowCount(); ++i)
      {
        gaf::RowRec const& r = idx->File.Row(i);
        if (r.Status == gaf::StatusPlayable)
        {
          raw += r.Codec == gaf::CodecRaw;
          dct += r.Codec == gaf::CodecDct;
          vbr += r.Codec == gaf::CodecVbr;
          fram += r.Codec == gaf::CodecFram;
        }
        curves += r.Status == gaf::StatusNotYetCurv;
        additive += (r.Kinds & gaf::KindAdditive) != 0;
        noData += r.Status == gaf::StatusNoData;
        checks += r.Status == gaf::StatusDecodeFailed;
      }
      for (uint32_t i = 0; i < idx->File.BankCount(); ++i)
        bankFailed += idx->File.Bank(i).Status == 1;
      std::string files;
      if (changed.empty() && !rootDiffers)
        files = "unchanged";
      else
      {
        std::string what;
        if (rootDiffers)
          what = "the data root: the list was made from " + RootWhere(listRoot, paths.Game);   // (no path: as L1)
        size_t shown = util::DiagnosticsOn() ? changed.size() : (changed.size() < 3 ? changed.size() : 3);
        for (size_t i = 0; i < shown; ++i)
          what += (what.empty() ? "" : ", ") + changed[i];
        if (shown < changed.size())
          what += Fmt(", and %u more", static_cast<unsigned>(changed.size() - shown));
        files = "changed (" + what + ")";
      }
      gaf::IndexHeader const& h = idx->File.Header();
      // (the stamps' paths: relative to the game folder, or full under a data root outside it, this one's or the
      // list's own: masked)
      SayForList(listRoot, "Game animations: list read in %d ms (index.bin %d KB, clips.bin %d MB): %u clips: playable "
        "kinds RAW %u, DCT %u, VBR %u, FRAM %u; curves %u (not read), additive %u, no data %u, bank failures %u, check "
        "failures %u; %u files checked: %s; held in memory %d KB", static_cast<int>(GetTickCount64() - t0),
        static_cast<int>(h.FileBytes >> 10), static_cast<int>(h.ClipsBytes >> 20), idx->File.RowCount(), raw, dct, vbr,
        fram, curves, additive, noData, bankFailed, checks, stamps, files.c_str(),
        static_cast<int>((h.FileBytes + lowerBytes + idx->Lower.capacity() * sizeof(std::string)) >> 10));
      // After a reading that made this list: the banks that failed, with their reasons (from the list itself, at most
      // HelperLogLines). Not after one that didn't (kept, failed, stopped): the list read is the one made before, and
      // its failed banks aren't this run's
      if (p.From == Pending::Build && p.Now == game_anims::Now::Ready && bankFailed)
      {
        unsigned said = 0;
        for (uint32_t i = 0; i < idx->File.BankCount() && said < HelperLogLines; ++i)
          if (idx->File.Bank(i).Status == 1)
          {
            gaf::BankRec const& b = idx->File.Bank(i);
            Say("Game animations: bank %s couldn't be read: %s", txt::BankShort(*idx, static_cast<uint16_t>(i)),
              *idx->File.Str(b.Why) ? idx->File.Str(b.Why) : "(no reason given)");
            ++said;
          }
        if (bankFailed > said)
          Say("Game animations: %u more banks couldn't be read", bankFailed - said);
      }
      if (checkDue)
        Say("%s", CheckingLog(reason));
    }

    // ---------------------------------------------------------------- the worker thread

    void Worker(bool build)
    {
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
      try
      {
        Paths paths = PathsNow();
        Pending p;
        if (build)
          RunHelper(true, paths, p);
        bool checkDue = false;
        CheckFor reason = CheckFor::Stamps;
        LoadList(p, paths, checkDue, reason);
        if (checkDue)
        {
          Pending c;
          c.Reason = reason;
          RunHelper(false, paths, c);
          bool again = false;
          CheckFor unused = CheckFor::Stamps;
          LoadList(c, paths, again, unused);
        }
      }
      catch (...)
      {
        g_Watching = false;
        try
        {
          std::lock_guard<std::mutex> lock(g_State);
          g_Pub.Now = game_anims::Now::Failed;
          g_Pub.Failure = Why::Generic;
          g_Pub.Message = "the tools ran out of memory while reading the list";
          g_Pub.CanRetry = true;
        }
        catch (...)
        {
        }
        Warn("Game animations: the list couldn't be read (out of memory?)");
      }
      try
      {
        std::lock_guard<std::mutex> lock(g_State);
        g_Busy = false;
      }
      catch (...)
      {
        g_Busy = false;
      }
    }

    void Launch(bool build)
    {
      try
      {
        std::thread([build] { Worker(build); }).detach();
      }
      catch (...)
      {
        std::lock_guard<std::mutex> lock(g_State);
        g_Busy = false;
        g_Pub.Now = game_anims::Now::Failed;
        g_Pub.Failure = Why::Generic;
        g_Pub.Message = "the tools couldn't start a thread for it";
        g_Pub.CanRetry = true;
      }
    }

    char const* NameOf(void* user, uint16_t id)
    {
      Index const* l = static_cast<Index const*>(user);
      return id < l->File.NameCount() ? l->File.Name(id) : nullptr;
    }
  }

  // ---------------------------------------------------------------- the parts for the tests (pure)

  RootFrom DataRootOf(std::wstring const& commandLine, std::wstring const& gameFolder, std::wstring& root)
  {
    root = Trimmed(Full(gameFolder));
    if (commandLine.empty())
      return RootFrom::GameFolder;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(commandLine.c_str(), &argc);
    if (!argv)
      return RootFrom::GameFolder;
    RootFrom how = RootFrom::GameFolder;
    try
    {
      for (int i = 1; i < argc; ++i)
        if (CompareStringOrdinal(argv[i], -1, L"-dataPath", -1, TRUE) == CSTR_EQUAL)
        {
          // A path can't hold '"': one in the value is a quote CommandLineToArgvW read as escaped ("D:\Mods\" ends in \"),
          // and what follows it was meant as the next arguments
          std::wstring value = i + 1 < argc ? argv[i + 1] : L"";
          value = value.substr(0, value.find(L'"'));
          if (value.empty())
          {
            how = RootFrom::NoValue;
            break;
          }
          root = Resolved(value, gameFolder);
          how = RootFrom::CommandLine;
          break;
        }
    }
    catch (...)
    {
      LocalFree(argv);
      throw;
    }
    LocalFree(argv);
    return how;
  }

  std::wstring Quote(std::wstring const& s)
  {
    std::wstring q = L"\"";
    size_t slashes = 0;
    for (wchar_t c : s)
    {
      if (c == L'\\')
      {
        ++slashes;
        continue;
      }
      if (c == L'"')
      {
        q.append(slashes * 2 + 1, L'\\');
        q += L'"';
      }
      else
      {
        q.append(slashes, L'\\');
        q += c;
      }
      slashes = 0;
    }
    q.append(slashes * 2, L'\\');
    q += L'"';
    return q;
  }

  std::wstring HelperArgs(bool build, std::wstring const& game, std::wstring const& data, std::wstring const& out,
    bool byHand)
  {
    return std::wstring(build ? L"build" : L"check") + L" --game " + Quote(game) + L" --data " + Quote(data) +
      L" --out " + Quote(out) + (byHand ? L" --by-hand" : L"");
  }

  std::string ByHandFile(std::wstring const& exe, std::wstring const& game, std::wstring const& data,
    std::wstring const& out, std::string* command)
  {
    std::string line = txt::Utf8(Quote(exe) + L" " + HelperArgs(true, game, data, out, true));
    if (command)
      *command = line;
    std::string batch;
    for (char c : line)
    {
      batch += c;
      if (c == '%')
        batch += '%';   // (a batch file reads %x% as a variable)
    }
    return "@echo off\r\n"
      "chcp 65001 >nul\r\n"
      "rem Written by the Cinematic Tools: reads the game's animations with the game closed (GAME > Pose > Game "
      "animations)\r\n" + batch + "\r\n"
      "pause\r\n";
  }

  namespace
  {
    // Whole tokens of a line split at spaces
    std::vector<std::string> Tokens(std::string const& line)
    {
      std::vector<std::string> t;
      size_t at = 0;
      while (at < line.size())
      {
        while (at < line.size() && line[at] == ' ')
          ++at;
        size_t end = line.find(' ', at);
        if (end == std::string::npos)
          end = line.size();
        if (end > at)
          t.push_back(line.substr(at, end - at));
        at = end;
      }
      return t;
    }

    bool Decimal(std::string const& s, double& v)
    {
      v = 0.0;
      bool digits = false, point = false;
      double scale = 0.1;
      for (char c : s)
      {
        if (c >= '0' && c <= '9')
        {
          digits = true;
          if (point)
          {
            v += (c - '0') * scale;
            scale *= 0.1;
          }
          else
            v = v * 10.0 + (c - '0');
        }
        else if (c == '.' && !point)
          point = true;
        else
          return false;
      }
      return digits;
    }
  }

  bool ParseResult(std::string const& text, HelperResult& r)
  {
    r = HelperResult();
    std::string line = text.substr(0, text.find('\n'));
    while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
      line.pop_back();
    r.Line = line;
    std::vector<std::string> t = Tokens(line);
    if (t.size() < 2 || t[0] != "MECGAH1")
      return false;
    bool ok = true, one = false;
    auto u32 = [&](std::string const& s) -> uint32_t
    {
      unsigned long long v = Number(s, one);
      ok = ok && one && v <= 0xFFFFFFFFull;
      return static_cast<uint32_t>(v);
    };
    auto i32 = [&](std::string const& s) -> int
    {
      unsigned long long v = Number(s, one);
      ok = ok && one && v <= 0x7FFFFFFFull;
      return static_cast<int>(v);
    };
    if (t[1] == "ok")
    {
      if (t.size() != 9)
        return false;
      r.Rows = u32(t[2]);
      r.Playable = u32(t[3]);
      r.ClipsBytes = Number(t[4], one);
      ok = ok && one;
      ok = ok && Decimal(t[5], r.Seconds);
      r.BanksRead = i32(t[6]);
      r.BanksFailed = i32(t[7]);
      r.BanksSharing = i32(t[8]);
      r.What = HelperResult::Ok;
    }
    else if (t[1] == "kept")
    {
      if (t.size() != 4)
        return false;
      r.BanksFailed = i32(t[2]);
      r.BanksSharing = i32(t[3]);
      r.What = HelperResult::Kept;
    }
    else if (t[1] == "error")
    {
      if (t.size() < 3)
        return false;
      r.Word = t[2];
      // The text: the rest of the line after the word, its own spaces kept
      size_t at = 0;
      for (int k = 0; k < 3; ++k)
      {
        while (at < line.size() && line[at] == ' ')
          ++at;
        while (at < line.size() && line[at] != ' ')
          ++at;
      }
      while (at < line.size() && line[at] == ' ')
        ++at;
      r.Text = line.substr(at);
      r.What = HelperResult::Error;
    }
    else if (t[1] == "same")
    {
      if (t.size() != 2)
        return false;
      r.What = HelperResult::Same;
    }
    else if (t[1] == "changed")
    {
      if (t.size() < 3)
        return false;
      r.ChangedCount = i32(t[2]);
      r.Names.assign(t.begin() + 3, t.end());
      r.What = HelperResult::Changed;
    }
    else
      return false;
    if (!ok)
      r.What = HelperResult::Unknown;
    return ok;
  }

  bool ParseProgress(char const* text, size_t bytes, ProgressLine& p)
  {
    ProgressLine q;
    size_t at = 0;
    auto skip = [&] { while (at < bytes && text[at] == ' ') ++at; };
    auto number = [&](unsigned long long& v) -> bool
    {
      skip();
      size_t from = at;
      v = 0;
      while (at < bytes && text[at] >= '0' && text[at] <= '9' && at - from < 19)
        v = v * 10 + static_cast<unsigned>(text[at++] - '0');
      return at > from && (at >= bytes || text[at] == ' ' || text[at] == '\r' || text[at] == '\n');
    };
    unsigned long long n[6];
    for (int k = 0; k < 6; ++k)
      if (!number(n[k]))
        return false;
    for (int k = 2; k < 6; ++k)
      if (n[k] > 0x7FFFFFFFull)
        return false;
    q.Done = n[0];
    q.Total = n[1];
    q.Bank = static_cast<int>(n[2]);
    q.Banks = static_cast<int>(n[3]);
    q.Clips = static_cast<int>(n[4]);
    q.MB = static_cast<int>(n[5]);
    skip();
    size_t end = at;
    while (end < bytes && text[end] != '\r' && text[end] != '\n' && text[end] != 0)
      ++end;
    while (end > at && text[end - 1] == ' ')
      --end;
    size_t length = end - at < sizeof(q.Name) - 1 ? end - at : sizeof(q.Name) - 1;
    memcpy(q.Name, text + at, length);
    q.Name[length] = 0;
    if (length == 1 && q.Name[0] == '-')
      q.Name[0] = 0;
    p = q;
    return true;
  }

  // ---------------------------------------------------------------- CT.log's mask, the data root's name, the drive

  namespace
  {
    // A UTF-8 text as UTF-16 units, each with the bytes of its code point [From, To) (a surrogate pair's two units
    // the same); a byte that isn't UTF-8 is one unit 0xFFFF, which no path holds
    struct Units
    {
      std::vector<wchar_t> U;
      std::vector<size_t> From, To;
    };

    void Decode(std::string const& s, Units& out)
    {
      out.U.clear();
      out.From.clear();
      out.To.clear();
      out.U.reserve(s.size());
      out.From.reserve(s.size());
      out.To.reserve(s.size());
      size_t i = 0, n = s.size();
      while (i < n)
      {
        unsigned char c = static_cast<unsigned char>(s[i]);
        uint32_t cp = 0;
        size_t length = 0;
        if (c < 0x80)
        {
          cp = c;
          length = 1;
        }
        else if (c >= 0xC2 && c <= 0xDF)
        {
          cp = c & 0x1Fu;
          length = 2;
        }
        else if (c >= 0xE0 && c <= 0xEF)
        {
          cp = c & 0x0Fu;
          length = 3;
        }
        else if (c >= 0xF0 && c <= 0xF4)
        {
          cp = c & 0x07u;
          length = 4;
        }
        bool ok = length > 0 && length <= n - i;
        for (size_t k = 1; ok && k < length; ++k)
        {
          unsigned char d = static_cast<unsigned char>(s[i + k]);
          ok = (d & 0xC0) == 0x80;
          cp = (cp << 6) | (d & 0x3Fu);
        }
        if (ok && length == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)))
          ok = false;
        if (ok && length == 4 && (cp < 0x10000 || cp > 0x10FFFF))
          ok = false;
        if (!ok)
        {
          out.U.push_back(static_cast<wchar_t>(0xFFFF));
          out.From.push_back(i);
          out.To.push_back(i + 1);
          ++i;
          continue;
        }
        if (cp >= 0x10000)
        {
          uint32_t v = cp - 0x10000;
          out.U.push_back(static_cast<wchar_t>(0xD800 + (v >> 10)));
          out.U.push_back(static_cast<wchar_t>(0xDC00 + (v & 0x3FFu)));
          for (int k = 0; k < 2; ++k)
          {
            out.From.push_back(i);
            out.To.push_back(i + length);
          }
        }
        else
        {
          out.U.push_back(static_cast<wchar_t>(cp));
          out.From.push_back(i);
          out.To.push_back(i + length);
        }
        i += length;
      }
    }

    wchar_t AsciiUpper(wchar_t c)
    {
      return c >= L'a' && c <= L'z' ? static_cast<wchar_t>(c - 32) : c;
    }

    // A character that goes on a file or folder name's run (so a path "ends" only before another): an ASCII letter or
    // digit or '_'; past ASCII a letter or a digit as Windows types it (GetStringTypeW: C1_ALPHA, C1_DIGIT), so "e"
    // with an accent, Cyrillic, CJK go on, punctuation and spaces past ASCII (U+00BB, U+2026, U+00A0, a curly quote)
    // don't. A surrogate (a character past U+FFFF: Windows gives a pair's units no letter type) and 0xFFFF (a byte that
    // isn't UTF-8) don't either: the path ends there and is masked
    bool NameGoesOn(wchar_t c)
    {
      if (c < 0x80)
        return (c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') || c == L'_';
      if (c == 0xFFFF || (c >= 0xD800 && c <= 0xDFFF))
        return false;
      WORD type = 0;
      return GetStringTypeW(CT_CTYPE1, &c, 1, &type) && (type & (C1_ALPHA | C1_DIGIT)) != 0;
    }

    bool StartsWith(std::wstring const& s, wchar_t const* prefix)
    {
      size_t n = wcslen(prefix);
      return s.size() >= n && s.compare(0, n, prefix) == 0;
    }

    // The path itself, or inside it
    bool SameOrInside(std::wstring const& p, std::wstring const& base)
    {
      if (base.empty() || p.size() < base.size())
        return false;
      if (p.size() == base.size())
        return SamePath(p, base);
      return SamePath(p.substr(0, base.size()), base) && (Slash(base.back()) || Slash(p[base.size()]));
    }

    // A path without the prefix of Windows' long or device form, its slashes made backslashes: \\?\C:\x and \\.\C:\x
    // are C:\x, \\?\UNC\server\share and \\.\UNC\server\share are \\server\share (RootWhere compares a -dataPath given
    // so). A bare \\?\ or \\.\ is left as it is: never "", which RootWhere reads as no root given (the game folder); a
    // bare \\?\UNC\ gives \\, which RootWhere reads as outside
    std::wstring Unprefixed(std::wstring p)
    {
      for (wchar_t& c : p)
        if (c == L'/')
          c = L'\\';
      if (p.size() <= 4 || p[0] != L'\\' || p[1] != L'\\' || (p[2] != L'?' && p[2] != L'.') || p[3] != L'\\')
        return p;
      if (p.size() >= 8 && AsciiUpper(p[4]) == L'U' && AsciiUpper(p[5]) == L'N' && AsciiUpper(p[6]) == L'C' &&
        p[7] == L'\\')
        return L"\\\\" + p.substr(8);
      return p.substr(4);
    }
  }

  std::string MaskPaths(std::string const& line, std::vector<PathMask> const& masks)
  {
    if (line.empty() || masks.empty())
      return line;
    struct Needle
    {
      std::vector<wchar_t> U;
      char const* Token;
    };
    std::vector<Needle> needles;
    for (PathMask const& m : masks)
    {
      if (!m.Token || m.Path.empty())
        continue;
      std::wstring p = m.Path;
      for (wchar_t& c : p)
        if (c == L'/')
          c = L'\\';
      // its spellings: as it is, and with (or without) the \\?\ prefix
      std::wstring forms[2] = { p, std::wstring() };
      if (StartsWith(p, L"\\\\?\\UNC\\"))
        forms[1] = L"\\\\" + p.substr(8);
      else if (StartsWith(p, L"\\\\?\\"))
        forms[1] = p.substr(4);
      else if (StartsWith(p, L"\\\\"))
        forms[1] = L"\\\\?\\UNC\\" + p.substr(2);
      else
        forms[1] = L"\\\\?\\" + p;
      for (std::wstring const& f : forms)
      {
        // (through UTF-8, as the line came: a lone surrogate is U+FFFD there)
        Units u;
        Decode(txt::Utf8(f), u);
        if (u.U.size() < 3)
          continue;
        needles.push_back({ std::move(u.U), m.Token });
      }
    }
    std::stable_sort(needles.begin(), needles.end(), [](Needle const& a, Needle const& b) { return a.U.size() > b.U.size(); });
    Units t;
    Decode(line, t);
    std::vector<wchar_t>& u = t.U;
    for (wchar_t& c : u)
      if (c == L'/')
        c = L'\\';
    std::string out;
    bool any = false;
    size_t copied = 0, n = u.size();
    for (size_t i = 0; i < n;)
    {
      bool hit = false;
      for (Needle const& nd : needles)
      {
        size_t m = nd.U.size();
        if (m > n - i)
          continue;
        wchar_t a = u[i], b = nd.U[0];
        if (a < 0x80 && b < 0x80 && AsciiUpper(a) != AsciiUpper(b))
          continue;
        if (CompareStringOrdinal(&u[i], static_cast<int>(m), nd.U.data(), static_cast<int>(m), TRUE) != CSTR_EQUAL)
          continue;
        size_t end = i + m;
        if (nd.U[m - 1] != L'\\' && end < n && NameGoesOn(u[end]))
          continue;
        if (!any)
        {
          out.reserve(line.size());
          any = true;
        }
        out.append(line, copied, t.From[i] - copied);
        out += nd.Token;
        // (a path that ends in its separator, a drive's root: the separator kept after the token, "<game>\Data" for
        // "D:\Data", not "<game>Data")
        if (nd.U[m - 1] == L'\\')
          out += line[t.From[end - 1]];
        copied = t.To[end - 1];
        i = end;
        hit = true;
        break;
      }
      if (!hit)
        ++i;
    }
    if (!any)
      return line;
    out.append(line, copied, std::string::npos);
    return out;
  }

  std::vector<PathMask> MasksFor(std::wstring const& game, std::wstring const& root, std::wstring const& listRoot,
    std::wstring const& profile, std::wstring const& tools)
  {
    std::vector<PathMask> masks;
    if (!game.empty())
      masks.push_back({ game, "<game>" });
    // (each outside the game folder and not one already masked: the first token given to a path is kept)
    auto outside = [&](std::wstring const& p, char const* token)
    {
      if (p.empty() || SameOrInside(p, game))
        return;
      for (PathMask const& m : masks)
        if (SamePath(m.Path, p))
          return;
      masks.push_back({ p, token });
    };
    outside(root, "<data root>");
    outside(listRoot, "<the list's data root>");
    outside(tools, "<tools folder>");
    if (!profile.empty())
      masks.push_back({ profile, "%USERPROFILE%" });
    return masks;
  }

  std::string RootWhere(std::wstring const& rootGiven, std::wstring const& gameGiven)
  {
    // (\\?\ and \\.\ taken off first: a -dataPath given as \\?\C:\Games\MEC\ModData is inside C:\Games\MEC)
    std::wstring root = Unprefixed(rootGiven), game = Unprefixed(gameGiven);
    if (root.empty() || SamePath(root, game))
      return "the game folder";
    if (SameOrInside(root, game))
      return txt::Utf8(root.substr(game.size() + (Slash(game.back()) ? 0 : 1))) + " in the game folder";
    return "a folder outside the game folder";
  }

  std::string VolumeOf(std::wstring const& folder, bool* known)
  {
    if (known)
      *known = false;
    wchar_t volume[MAX_PATH] = L"";
    if (!GetVolumePathNameW(folder.c_str(), volume, MAX_PATH))
      return txt::Utf8(folder);   // (the UI may show a path; CT.log has "?" for it, VolumeForLog)
    if (known)
      *known = true;
    std::wstring v = Trimmed(volume);
    return txt::Utf8(v.size() == 3 && v[1] == L':' ? v.substr(0, 2) : v);
  }

  std::string VolumeForLog(std::string const& volume, bool known)
  {
    if (!known)
      return "?";
    bool drive = volume.size() == 2 && volume[1] == ':';
    return drive ? volume : std::string("the volume Cinematic Tools is on");
  }

  // ---------------------------------------------------------------- the public calls

  State Get()
  {
    std::lock_guard<std::mutex> lock(g_State);
    return g_Pub;
  }

  void Touch()
  {
    {
      std::lock_guard<std::mutex> lock(g_State);
      if (g_Touched)
        return;
      g_Touched = true;
      if (g_Busy)
        return;
      g_Busy = true;
      g_Pub.Now = game_anims::Now::Loading;
    }
    Launch(false);
  }

  void StartReading()
  {
    {
      std::lock_guard<std::mutex> lock(g_State);
      if (g_Busy)
        return;
      g_Busy = true;
      g_Touched = true;
      g_Cancel = false;
      State& s = g_Pub;
      s.Now = game_anims::Now::Building;
      s.Running = Progress();
      s.Failure = Why::None;
      s.Message.clear();
      s.CanRetry = false;
      s.SharingFailed = s.Banks = 0;
      s.ByHandCommand.clear();
      s.LeftGB = s.NeedGB = s.FreeGB = 0;
    }
    Launch(true);
  }

  void Stop()
  {
    g_Cancel = true;
    HANDLE copy = nullptr;
    {
      std::lock_guard<std::mutex> lock(g_State);
      if (g_Process)
        DuplicateHandle(GetCurrentProcess(), g_Process, GetCurrentProcess(), &copy, SYNCHRONIZE | PROCESS_TERMINATE, FALSE, 0);
    }
    if (copy)
    {
      TerminateProcess(copy, 1);
      WaitForSingleObject(copy, StopWaitMs);
      CloseHandle(copy);
    }
  }

  void OnFrame(double realDt)
  {
    if (!g_Watching)
      return;
    ++g_Frames;
    if (realDt > 0.05)
      ++g_SlowFrames;
  }

  size_t LiveBytes()
  {
    return g_Live.load();
  }

  std::shared_ptr<pose_game_clips::Data const> ReadClip(Index const& list, uint32_t row, std::string& why)
  {
    size_t reserved = 0;
    try
    {
      why.clear();
      std::string label = txt::Label(list, row);
      if (row >= list.File.RowCount())
      {
        why = txt::ReadFailed(label.c_str(), "it isn't in the list");
        return nullptr;
      }
      gaf::RowRec const& r = list.File.Row(row);
      if (r.Status != gaf::StatusPlayable || r.DataBytes == 0)
      {
        why = txt::ReadFailed(label.c_str(), "it has no data in clips.bin");
        return nullptr;
      }
      size_t need = r.DataBytes;
      // The floor and the budget, before anything is allocated for it
      unsigned long long left = CommitLeft ? CommitLeft() : ~0ull;
      if (left < ClipFloor + need)
      {
        why = txt::ReadFailed(label.c_str(), txt::LowMemoryForClip(left / GB));
        return nullptr;
      }
      size_t was = g_Live.load();
      for (;;)
      {
        if (need > LiveCap || was > LiveCap - need)
        {
          why = txt::OverBudget(label.c_str(), was, need);
          return nullptr;
        }
        if (g_Live.compare_exchange_weak(was, was + need))
          break;
      }
      reserved = need;
      std::vector<char> blob;
      std::string readWhy;
      if (!gac::ReadBlob(list.Folder + L"\\clips.bin", list.BuildId, r, blob, readWhy))
      {
        ReleaseLive(reserved);
        reserved = 0;
        why = txt::ReadFailed(label.c_str(), readWhy);
        return nullptr;
      }
      // FromBlob takes the reservation over (handed back by its Data, or at once if it refuses the blob)
      reserved = 0;
      std::shared_ptr<pose_game_clips::Data const> d = pose_game_clips::FromBlob(std::move(blob), r, list.File.List(r),
        NameOf, const_cast<Index*>(&list), need, readWhy);
      if (!d)
        why = txt::ReadFailed(label.c_str(), readWhy);
      return d;
    }
    catch (...)
    {
      if (reserved)
        ReleaseLive(reserved);
      try
      {
        why = txt::ReadFailed(txt::Label(list, row).c_str(), "out of memory");
      }
      catch (...)
      {
        why.clear();
      }
      return nullptr;
    }
  }

  void ForTests_Set(State const& s)
  {
    std::lock_guard<std::mutex> lock(g_State);
    g_Pub = s;
    g_Touched = true;
  }

  void ForTests_Deadline(unsigned long long ms)
  {
    g_DeadlineMs = ms ? ms : DeadlineMs;
  }

  void ForTests_Reset()
  {
    {
      std::lock_guard<std::mutex> mask(g_MaskMutex);   // (taken alone, as everywhere)
      g_MaskRoot.clear();
      g_MaskTools.clear();
    }
    std::lock_guard<std::mutex> lock(g_State);
    g_Pub = State();
    g_Touched = g_Busy = g_Cleaned = g_RootKnown = g_SaidRoot = false;
    g_Root.clear();
    g_RootHow = RootFrom::GameFolder;
    g_Checked.clear();
    g_StaleKnown = false;
    g_StaleBuild = 0;
    g_StaleWhat.clear();
    g_StaleReason = CheckFor::Stamps;
    g_StaleUnchecked = false;
    g_Cancel = false;
  }

  bool Busy()
  {
    std::lock_guard<std::mutex> lock(g_State);
    return g_Busy;
  }
}
