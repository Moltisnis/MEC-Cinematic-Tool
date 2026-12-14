#include "GameVoices.h"
#include "GameAnims.h"
#include "../Util/Util.h"
#include <Windows.h>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

namespace game_voices
{
  namespace
  {
    const wchar_t ToolsFolder[] = L"Cinematic Tools";
    const wchar_t HelperFolder[] = L"Cinematic Tools\\GameVoices";
    const wchar_t VoicesFolder[] = L"Cinematic Tools\\Voices";
    const wchar_t HelperExe[] = L"GameVoicesHelper.exe";
    const char HelperShown[] = "Cinematic Tools\\GameVoices\\GameVoicesHelper.exe";

    enum JobKind { ReadOnly, RunList, Make };
    struct Job { JobKind Kind = ReadOnly; Line L; int HeldId = 0; double At = 0; unsigned Tag = 0; };

    struct Shared
    {
      std::mutex M;
      State S;
      std::deque<Job> Jobs;
      std::deque<Made> Done;
      bool Worker = false, Touched = false;
      void* JobObject = nullptr;
    };
    // (never freed: a worker thread may still run while the statics go at the game's end)
    Shared& G()
    {
      static Shared* s = new Shared;
      return *s;
    }

    std::wstring Wide(std::string const& s)
    {
      if (s.empty())
        return std::wstring();
      int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
      std::wstring w(n > 0 ? n : 0, L'\0');
      if (n > 0)
        MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
      return w;
    }

    std::wstring Full(std::wstring const& rel)
    {
      wchar_t buf[MAX_PATH * 2];
      DWORD n = GetFullPathNameW(rel.c_str(), MAX_PATH * 2, buf, nullptr);
      return n > 0 && n < MAX_PATH * 2 ? std::wstring(buf, n) : rel;
    }

    std::wstring GameFolderReal()
    {
      wchar_t buf[MAX_PATH * 2];
      DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
      std::wstring s(buf, n < MAX_PATH * 2 ? n : 0);
      size_t slash = s.find_last_of(L"\\/");
      return slash == std::wstring::npos ? s : s.substr(0, slash);
    }

    std::wstring DataRoot(std::wstring const& game)
    {
      std::wstring root;
      return game_anims::DataRootOf(GetCommandLineW(), game, root) == game_anims::RootFrom::CommandLine ? root :
        std::wstring();
    }

    std::string LowerAscii(std::string s)
    {
      for (char& c : s)
        if (c >= 'A' && c <= 'Z')
          c = (char)(c - 'A' + 'a');
      return s;
    }

    // Curly quotes as plain ones: the tools' font has no curly ones, and a keyboard types plain ones
    std::string PlainQuotes(std::string const& s)
    {
      std::string out;
      for (size_t k = 0; k < s.size(); ++k)
      {
        unsigned char last = s.compare(k, 2, "\xE2\x80") == 0 && k + 2 < s.size() ? (unsigned char)s[k + 2] : 0;
        bool one = last == 0x98 || last == 0x99, two = last == 0x9C || last == 0x9D;
        out += one ? '\'' : two ? '"' : s[k];
        if (one || two)
          k += 2;
      }
      return out;
    }

    // A text for CT.log with no one's folders in it
    std::string Masked(std::string const& text)
    {
      wchar_t profile[MAX_PATH * 2];
      DWORD n = GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH * 2);
      std::wstring game = GameFolder();
      return game_anims::MaskPaths(text, game_anims::MasksFor(game, DataRoot(game), std::wstring(),
        std::wstring(profile, n < MAX_PATH * 2 ? n : 0), Full(L".")));
    }

    bool Digits(std::string const& s, size_t most)
    {
      if (s.empty() || s.size() > most)
        return false;
      for (char c : s)
        if (c < '0' || c > '9')
          return false;
      return true;
    }

    bool RunHelperReal(std::wstring const& exe, std::wstring const& args, std::wstring const& folder,
      unsigned long timeoutMs, unsigned long& exitCode, std::string& why)
    {
      exitCode = 0;
      Shared& g = G();
      HANDLE job;
      {
        std::lock_guard<std::mutex> lock(g.M);
        if (!g.JobObject)
        {
          HANDLE j = CreateJobObjectW(nullptr, nullptr);
          JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
          limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
          limits.ProcessMemoryLimit = 256u << 20;
          if (j && !SetInformationJobObject(j, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
          {
            CloseHandle(j);
            j = nullptr;
          }
          g.JobObject = j;
        }
        job = (HANDLE)g.JobObject;
      }
      if (!job)
      {
        why = "its job (ended with the game, 256 MB) couldn't be made";
        return false;
      }
      std::wstring line = game_anims::Quote(exe) + L" " + args;
      std::vector<wchar_t> buf(line.begin(), line.end());
      buf.push_back(L'\0');
      STARTUPINFOW si = {};
      si.cb = sizeof(si);
      PROCESS_INFORMATION pi = {};
      if (!CreateProcessW(exe.c_str(), buf.data(), nullptr, nullptr, FALSE,
        IDLE_PRIORITY_CLASS | CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, folder.c_str(), &si, &pi))
      {
        why = "it couldn't be started (error " + std::to_string(GetLastError()) + ")";
        return false;
      }
      if (!AssignProcessToJobObject(job, pi.hProcess))
      {
        DWORD e = GetLastError();
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        why = "it couldn't be put in its job (error " + std::to_string(e) + ")";
        return false;
      }
      ResumeThread(pi.hThread);
      CloseHandle(pi.hThread);
      bool ended = WaitForSingleObject(pi.hProcess, timeoutMs) == WAIT_OBJECT_0;
      if (!ended)
      {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
        why = "it ran longer than " + std::to_string(timeoutMs / 60000) + " minutes and was ended";
      }
      DWORD code = 1;
      GetExitCodeProcess(pi.hProcess, &code);
      CloseHandle(pi.hProcess);
      exitCode = code;
      return ended;
    }

    bool FileThereReal(std::wstring const& path)
    {
      DWORD a = GetFileAttributesW(path.c_str());
      return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
    }

    bool ReadFileTextReal(std::wstring const& path, unsigned long long most, std::string& text)
    {
      text.clear();
      HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (h == INVALID_HANDLE_VALUE)
        return false;
      LARGE_INTEGER size = {};
      bool ok = GetFileSizeEx(h, &size) && size.QuadPart >= 0 && (unsigned long long)size.QuadPart <= most;
      if (ok)
      {
        text.resize((size_t)size.QuadPart);
        size_t got = 0;
        while (ok && got < text.size())
        {
          DWORD n = 0, ask = (DWORD)std::min<size_t>(text.size() - got, 1u << 24);
          ok = ReadFile(h, &text[got], ask, &n, nullptr) && n > 0;
          got += n;
        }
      }
      CloseHandle(h);
      if (!ok)
        text.clear();
      return ok;
    }

    std::string WhyFromResult(std::wstring const& folder, unsigned long code, std::string* wordOut = nullptr)
    {
      std::string text, word, why;
      if (ReadFileText(folder + L"\\result.txt", 4096, text))
        why = ResultError(text, &word);
      if (wordOut)
        *wordOut = word;
      if (!why.empty())
        return why + (word == "missing" ? " (the game's files may have changed since its voice lines were read: read "
          "them again)" : "");
      if (code == 3)
        return "another run of GameVoicesHelper.exe holds its folder";
      if (code == 2)
        return "GameVoicesHelper.exe didn't take its arguments (another version?)";
      return "GameVoicesHelper.exe ended with code " + std::to_string(code);
    }

    // The list run by hand (written after Windows refused a game file while the game ran): UTF-8, CRLF, % doubled
    bool WriteByHand(std::wstring const& exe, std::wstring const& game, std::wstring const& data, std::wstring const& out)
    {
      std::string text = ByHandText(exe, game, data, out);
      std::wstring path = out + L"\\" + ByHandName;
      HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (h == INVALID_HANDLE_VALUE)
        return false;
      DWORD n = 0;
      bool ok = WriteFile(h, text.data(), (DWORD)text.size(), &n, nullptr) && n == text.size();
      CloseHandle(h);
      return ok;
    }

    // (an earlier run's answer is never read as the next one's)
    void ForgetResult(std::wstring const& folder)
    {
      DeleteFileW((folder + L"\\result.txt").c_str());
    }

    void Fail(std::string const& why)
    {
      Shared& g = G();
      std::lock_guard<std::mutex> lock(g.M);
      g.S.What = Now::Failed;
      g.S.Message = why;
    }

    void DoList(bool run)
    {
      std::wstring folder = Full(HelperFolder), exe = folder + L"\\" + HelperExe;
      bool there = FileThere(exe);
      {
        Shared& g = G();
        std::lock_guard<std::mutex> lock(g.M);
        g.S.HelperThere = there;
      }
      std::string why;
      if (run)
      {
        if (!there)
        {
          Fail("The game's voice lines couldn't be read: " + std::string(HelperShown) + " isn't there (it comes with "
            "the tools).");
          util::log::Write("Game voices: %s isn't there: no list run", HelperShown);
          return;
        }
        std::wstring game = GameFolder();
        unsigned long code = 0;
        ULONGLONG t0 = GetTickCount64();
        ForgetResult(folder);
        bool ran = RunHelper(exe, ListArgs(game, DataRoot(game), folder), folder, ListMs, code, why);
        if (!ran || code != 0)
        {
          std::string word;
          if (ran)
            why = WhyFromResult(folder, code, &word);
          if (word == "sharing")
            why += WriteByHand(exe, game, DataRoot(game), folder) ? std::string(". Close the game, then run Cinematic "
              "Tools\\GameVoices\\") + ByHandShown + " (in the game folder); its list is read the next time Game lines "
              "open." : ". Close the game and read them again.";
          Fail("The game's voice lines couldn't be read: " + why);
          util::log::Write("Game voices: the list run failed (%s)", Masked(why).c_str());
          return;
        }
        util::log::Write("Game voices: GameVoicesHelper.exe listed the voice lines in %.1f s",
          (GetTickCount64() - t0) / 1000.0);
      }
      std::string text;
      if (!ReadFileText(folder + L"\\list.tsv", MaxListBytes, text))
      {
        Shared& g = G();
        std::lock_guard<std::mutex> lock(g.M);
        if (run)
        {
          g.S.What = Now::Failed;
          g.S.Message = "The game's voice lines were read, but their list (list.tsv) couldn't be.";
        }
        else if (g.S.What == Now::Reading)
          g.S.What = g.S.Lines ? Now::Ready : Now::None;
        return;
      }
      std::shared_ptr<List> list = std::make_shared<List>();
      if (!ParseList(text, *list, why))
      {
        Fail("The list of the game's voice lines " + why + ": read them again.");
        util::log::Write("Game voices: list.tsv %s", Masked(why).c_str());
        return;
      }
      if (list->Skipped)
        util::log::Write("Game voices: list.tsv: %u rows didn't read and were left out", list->Skipped);
      Shared& g = G();
      std::lock_guard<std::mutex> lock(g.M);
      g.S.Lines = list;
      g.S.What = Now::Ready;
      g.S.Message.clear();
    }

    void DoMake(Job const& j)
    {
      Made m;
      m.HeldId = j.HeldId;
      m.At = j.At;
      m.Tag = j.Tag;
      m.File = j.L.File;
      std::wstring folder = Full(HelperFolder), exe = folder + L"\\" + HelperExe, voices = Full(VoicesFolder);
      std::wstring to = voices + L"\\" + Wide(j.L.File);
      if (FileThere(to))
        m.Ok = true;
      else if (!FileThere(exe))
        m.Why = std::string(HelperShown) + " isn't there (it comes with the tools)";
      else
      {
        CreateDirectoryW(ToolsFolder, nullptr);
        CreateDirectoryW(voices.c_str(), nullptr);
        std::wstring game = GameFolder();
        unsigned long code = 0;
        std::string why;
        ForgetResult(folder);
        bool ran = RunHelper(exe, MakeArgs(game, DataRoot(game), folder, j.L.Chunk, j.L.At, to), folder, MakeMs, code, why);
        if (ran && code == 0 && FileThere(to))
          m.Ok = true;
        else
          m.Why = ran ? (code == 0 ? std::string("GameVoicesHelper.exe made no file") : WhyFromResult(folder, code)) : why;
      }
      if (!m.Ok)
        util::log::Write("Game voices: %s couldn't be made (%s)", m.File.c_str(), Masked(m.Why).c_str());
      Shared& g = G();
      std::lock_guard<std::mutex> lock(g.M);
      g.Done.push_back(m);
      while (g.Done.size() > 64)
        g.Done.pop_front();
    }

    unsigned MakesWaiting(Shared const& g)
    {
      unsigned n = 0;
      for (Job const& j : g.Jobs)
        n += j.Kind == Make ? 1 : 0;
      return n;
    }

    // A job ended by an exception (why: at most 15 characters, so it needs no memory); throws nothing itself
    void JobFailed(Job& j, char const* why)
    {
      Shared& g = G();
      try
      {
        std::lock_guard<std::mutex> lock(g.M);
        if (j.Kind == Make)
        {
          Made m;
          m.HeldId = j.HeldId;
          m.At = j.At;
          m.Tag = j.Tag;
          m.File.swap(j.L.File);
          m.Why = why;
          g.Done.push_back(std::move(m));
        }
        else
        {
          g.S.What = Now::Failed;
          g.S.Message = why;
          g.S.Message = std::string("The game's voice lines couldn't be read: ") + why;
        }
      }
      catch (...)
      {
      }
    }

    void Work()
    {
      Shared& g = G();
      for (;;)
      {
        Job j;
        // (an exception that leaves a thread ends the game)
        try
        {
          {
            std::lock_guard<std::mutex> lock(g.M);
            if (g.Jobs.empty())
            {
              g.Worker = false;
              g.S.Making.clear();
              g.S.Waiting = 0;
              return;
            }
            j = std::move(g.Jobs.front());
            g.Jobs.pop_front();
            if (j.Kind == Make)
            {
              g.S.Making = j.L.File;
              g.S.Waiting = MakesWaiting(g);
            }
            else
            {
              g.S.Making.clear();
              g.S.What = j.Kind == RunList ? Now::Listing : (g.S.What == Now::None ? Now::Reading : g.S.What);
            }
          }
          if (j.Kind == Make)
            DoMake(j);
          else
            DoList(j.Kind == RunList);
        }
        catch (std::bad_alloc const&)
        {
          JobFailed(j, "out of memory");
        }
        catch (...)
        {
          JobFailed(j, "an error");
        }
      }
    }

    bool StartThreadReal(void (*work)())
    {
      try
      {
        std::thread(work).detach();
        return true;
      }
      catch (...)
      {
        return false;
      }
    }

    // The jobs' thread, started when there's none (under g.M); false: it couldn't be, and nothing waits any more
    bool Kick(Shared& g)
    {
      if (g.Worker || g.Jobs.empty())
        return true;
      g.Worker = StartThread(Work);
      if (!g.Worker)
        g.Jobs.clear();
      return g.Worker;
    }

    void KickList(Shared& g)
    {
      if (Kick(g))
        return;
      g.S.What = Now::Failed;
      g.S.Message = "A thread to read the game's voice lines couldn't be started.";
    }
  }

  bool (*RunHelper)(std::wstring const&, std::wstring const&, std::wstring const&, unsigned long, unsigned long&,
    std::string&) = RunHelperReal;
  bool (*FileThere)(std::wstring const&) = FileThereReal;
  std::wstring (*GameFolder)() = GameFolderReal;
  bool (*ReadFileText)(std::wstring const&, unsigned long long, std::string&) = ReadFileTextReal;
  bool (*StartThread)(void (*)()) = StartThreadReal;

  State Get()
  {
    Shared& g = G();
    std::lock_guard<std::mutex> lock(g.M);
    return g.S;
  }

  void Touch()
  {
    Shared& g = G();
    std::lock_guard<std::mutex> lock(g.M);
    if (g.Touched)
      return;
    g.Touched = true;
    Job j;
    j.Kind = ReadOnly;
    g.Jobs.push_back(j);
    KickList(g);
  }

  void StartListing()
  {
    Shared& g = G();
    std::lock_guard<std::mutex> lock(g.M);
    g.Touched = true;
    if (g.S.What == Now::Listing)
      return;
    for (Job const& j : g.Jobs)
      if (j.Kind != Make)
        return;
    Job j;
    j.Kind = RunList;
    g.Jobs.push_back(j);
    KickList(g);
  }

  void Find(List const& list, std::string const& typed, std::vector<uint32_t>& out)
  {
    out.clear();
    std::string words = PlainQuotes(typed);
    std::vector<std::string> w;
    std::string one;
    for (size_t k = 0; k <= words.size(); ++k)
    {
      char c = k < words.size() ? words[k] : ' ';
      if (c == ' ' || c == '\t')
      {
        if (!one.empty())
          w.push_back(LowerAscii(one));
        one.clear();
      }
      else
        one += c;
    }
    for (size_t k = 0; k < list.Lines.size(); ++k)
    {
      bool all = true;
      for (std::string const& x : w)
        if (list.Lines[k].Lower.find(x) == std::string::npos)
        {
          all = false;
          break;
        }
      if (all)
        out.push_back((uint32_t)k);
    }
  }

  Ask Want(Line const& line, int heldId, double at, std::string& why, unsigned tag)
  {
    why.clear();
    if (!FileNameOk(line.File))
    {
      why = "Not a sound file name the tools take: " + line.File;
      return Ask::Refused;
    }
    if (FileThere(Full(VoicesFolder) + L"\\" + Wide(line.File)))
      return Ask::There;
    Shared& g = G();
    std::lock_guard<std::mutex> lock(g.M);
    unsigned waiting = MakesWaiting(g) + (g.S.Making.empty() ? 0 : 1);
    if (waiting >= MaxWaiting)
    {
      why = std::to_string(waiting) + " lines are being made already: pick this one again once they're done.";
      return Ask::Refused;
    }
    Job j;
    j.Kind = Make;
    j.L = line;
    j.HeldId = heldId;
    j.At = at;
    j.Tag = tag;
    g.Jobs.push_back(j);
    if (!Kick(g))
    {
      why = "A thread to make it couldn't be started: pick it again.";
      return Ask::Refused;
    }
    g.S.Waiting = MakesWaiting(g);
    return Ask::Queued;
  }

  bool TakeMade(Made& m)
  {
    Shared& g = G();
    std::lock_guard<std::mutex> lock(g.M);
    if (g.Done.empty())
      return false;
    m = g.Done.front();
    g.Done.pop_front();
    return true;
  }

  bool FileNameOk(std::string const& file)
  {
    static const char head[] = "Game - ";
    size_t n = file.size(), h = sizeof(head) - 1;
    if (n < h + 5 || n > 160 || file.compare(0, h, head) != 0 || file.compare(n - 4, 4, ".wav") != 0)
      return false;
    for (char c : file)
      if ((unsigned char)c < 32 || strchr("\\/:*?\"<>|", c))
        return false;
    return true;
  }

  bool ParseList(std::string const& text, List& out, std::string& why)
  {
    out = List();
    std::vector<std::string> lines;
    size_t p = 0;
    while (p < text.size())
    {
      size_t e = text.find('\n', p);
      if (e == std::string::npos)
        e = text.size();
      std::string l = text.substr(p, e - p);
      if (!l.empty() && l.back() == '\r')
        l.pop_back();
      lines.push_back(l);
      p = e + 1;
    }
    auto fields = [](std::string const& l)
    {
      std::vector<std::string> f;
      size_t a = 0;
      for (;;)
      {
        size_t t = l.find('\t', a);
        f.push_back(l.substr(a, t == std::string::npos ? std::string::npos : t - a));
        if (t == std::string::npos)
          return f;
        a = t + 1;
      }
    };
    if (lines.empty())
    {
      why = "is empty";
      return false;
    }
    std::vector<std::string> head = fields(lines[0]);
    if (head.size() < 5 || head[0] != ListMagic || head[1] != "list" || head[2] != "1" || !Digits(head[4], 9))
    {
      why = "isn't one this version of the tools reads";
      return false;
    }
    unsigned long long said = strtoull(head[4].c_str(), nullptr, 10);
    unsigned long long rows = 0;
    for (size_t k = 1; k < lines.size(); ++k)
    {
      if (lines[k].empty())
        continue;
      ++rows;
      std::vector<std::string> f = fields(lines[k]);
      bool ok = f.size() == 11 && !f[0].empty() && FileNameOk(f[1]) && !f[2].empty() && f[8].size() == 40 &&
        Digits(f[4], 6) && Digits(f[5], 6) && Digits(f[6], 2) && Digits(f[9], 10);
      for (size_t c = 0; ok && c < 40; ++c)
        ok = (f[8][c] >= '0' && f[8][c] <= '9') || (f[8][c] >= 'a' && f[8][c] <= 'f');
      double seconds = 0;
      if (ok)
      {
        char* end = nullptr;
        errno = 0;
        seconds = strtod(f[7].c_str(), &end);
        ok = end && *end == '\0' && !f[7].empty() && errno == 0 && std::isfinite(seconds) && seconds >= 0 && seconds <= 86400;
      }
      unsigned long long at = ok ? strtoull(f[9].c_str(), nullptr, 10) : 0;
      if (!ok || at > 0xFFFFFFFFull)
      {
        ++out.Skipped;
        continue;
      }
      Line l;
      l.Key = f[0];
      l.File = f[1];
      l.Name = f[2];
      l.Category = f[3];
      l.Variation = (uint32_t)strtoul(f[4].c_str(), nullptr, 10);
      l.Variations = (uint32_t)strtoul(f[5].c_str(), nullptr, 10);
      l.Channels = (uint32_t)strtoul(f[6].c_str(), nullptr, 10);
      l.Seconds = seconds;
      l.Chunk = f[8];
      l.At = (uint32_t)at;
      l.Text = PlainQuotes(f[10]);
      // (its shown name: the file's without "Game - " and ".wav")
      l.Lower = LowerAscii(l.Name + "\n" + l.File.substr(7, l.File.size() - 11) + "\n" + l.Text);
      out.Lines.push_back(std::move(l));
    }
    if (rows != said)
    {
      why = "ends early (" + std::to_string(rows) + " of its " + std::to_string(said) + " rows)";
      out = List();
      return false;
    }
    return true;
  }

  std::string ResultError(std::string const& text, std::string* word)
  {
    if (word)
      word->clear();
    std::string head = std::string(ListMagic) + " error ";
    if (text.compare(0, head.size(), head) != 0)
      return std::string();
    std::string rest = text.substr(head.size());
    size_t end = rest.find_first_of("\r\n");
    if (end != std::string::npos)
      rest.resize(end);
    size_t sp = rest.find(' ');
    if (word)
      *word = rest.substr(0, sp);
    return sp == std::string::npos ? rest : rest.substr(sp + 1);
  }

  std::wstring ListArgs(std::wstring const& game, std::wstring const& data, std::wstring const& out)
  {
    return L"list --game " + game_anims::Quote(game) + L" --data " + game_anims::Quote(data) + L" --out " +
      game_anims::Quote(out);
  }

  std::wstring MakeArgs(std::wstring const& game, std::wstring const& data, std::wstring const& out,
    std::string const& chunk, uint32_t at, std::wstring const& to)
  {
    return L"decode --game " + game_anims::Quote(game) + L" --data " + game_anims::Quote(data) + L" --out " +
      game_anims::Quote(out) + L" --chunk " + Wide(chunk) + L" --at " + std::to_wstring(at) + L" --to " +
      game_anims::Quote(to);
  }

  std::string ByHandText(std::wstring const& exe, std::wstring const& game, std::wstring const& data, std::wstring const& out)
  {
    std::wstring line = game_anims::Quote(exe) + L" " + ListArgs(game, data, out);
    int n = WideCharToMultiByte(CP_UTF8, 0, line.data(), (int)line.size(), nullptr, 0, nullptr, nullptr);
    std::string command(n > 0 ? n : 0, '\0');
    if (n > 0)
      WideCharToMultiByte(CP_UTF8, 0, line.data(), (int)line.size(), &command[0], n, nullptr, nullptr);
    std::string doubled;
    for (char c : command)
    {
      doubled += c;
      if (c == '%')
        doubled += '%';
    }
    return "@echo off\r\nchcp 65001 >nul\r\n" + doubled + "\r\npause\r\n";
  }

  void ForTests_Reset()
  {
    Shared& g = G();
    std::lock_guard<std::mutex> lock(g.M);
    g.S = State();
    g.Jobs.clear();
    g.Done.clear();
    g.Touched = false;
  }

  bool ForTests_WaitIdle(unsigned long ms)
  {
    ULONGLONG end = GetTickCount64() + ms;
    for (;;)
    {
      {
        Shared& g = G();
        std::lock_guard<std::mutex> lock(g.M);
        if (!g.Worker)
          return true;
      }
      if (GetTickCount64() > end)
        return false;
      Sleep(1);
    }
  }
}
