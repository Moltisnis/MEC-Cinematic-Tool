// GameAnimsHelper: the build and check commands. See Build.h.
#include "Build.h"
#include "Cas.h"
#include "Decode.h"
#include "Gd.h"
#include "Rows.h"
#include "../CT_MirrorsEdge/Camera/GameAnimsCache.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <psapi.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <new>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace build
{
  namespace
  {
    namespace gaf = game_anims_format;
    namespace gac = game_anims_cache;
    using sb::Fmt;

    const float MaxValue = 1e6f;           // pose_game_clips::FromBlob refuses a value over this (the game's largest: 4.4e4)
    const double ProgressSeconds = 0.25;   // progress.txt at most this often (design 4.1)
    const int RenameTries = 10;            // and 100 ms apart (design 4.9)
    const size_t NotesLogged = 5;          // a bank's n != n2 lines written to helper.log (all are counted)
    const size_t DecodeWarnings = 50;      // clips that failed their checks, written to helper.log one by one

    double Seconds()
    {
      LARGE_INTEGER f, t;
      QueryPerformanceFrequency(&f);
      QueryPerformanceCounter(&t);
      return (double)t.QuadPart / (double)f.QuadPart;
    }

    std::string ShortOf(std::string const& name)
    {
      size_t s = name.rfind('/');
      return s == std::string::npos ? name : name.substr(s + 1);
    }

    std::string LowerAscii(std::string s)
    {
      for (char& c : s)
        if (c >= 'A' && c <= 'Z')
          c = (char)(c - 'A' + 'a');
      return s;
    }

    std::wstring LowerW(std::wstring s)
    {
      for (wchar_t& c : s)
        if (c >= L'A' && c <= L'Z')
          c = (wchar_t)(c - L'A' + L'a');
      return s;
    }

    std::string CodecWord(uint32_t c)
    {
      char s[5] = { (char)(c >> 24), (char)(c >> 16), (char)(c >> 8), (char)c, 0 };
      std::string r;
      for (int i = 0; i < 4; ++i)
        if (s[i] >= 0x21 && s[i] < 0x7F)
          r += s[i];
      return r.empty() ? Fmt("0x%08X", c) : r;
    }

    int Error(Env const& e, char const* word, std::string const& text)
    {
      std::string line = Fmt("%s error %s %s", ResultMagic, word, text.c_str());
      e.Log(line);
      if (!e.Result(line))
        e.Error("result.txt couldn't be written\n");
      e.Error(line + "\n");
      return 1;
    }

    // a file's size and last write time, read as the DLL reads them (FileBasicInfo, FileStandardInfo)
    bool Stat(std::wstring const& path, uint64_t& size, uint64_t& lastWrite)
    {
      HANDLE f = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (f == INVALID_HANDLE_VALUE)
        return false;
      FILE_BASIC_INFO basic = {};
      FILE_STANDARD_INFO standard = {};
      bool ok = GetFileInformationByHandleEx(f, FileBasicInfo, &basic, sizeof basic) &&
        GetFileInformationByHandleEx(f, FileStandardInfo, &standard, sizeof standard);
      CloseHandle(f);
      if (!ok)
        return false;
      size = (uint64_t)standard.EndOfFile.QuadPart;
      lastWrite = (uint64_t)basic.LastWriteTime.QuadPart;
      return true;
    }

    // POSIX rename over a file another program holds open with FILE_SHARE_DELETE (where MoveFileExW gives error 5:
    // tests\part1's finding). Windows 10 1607 and later; elsewhere it fails and the caller keeps MoveFileExW's error.
    bool PosixReplace(std::wstring const& from, std::wstring const& to)
    {
      HANDLE f = CreateFileW(from.c_str(), DELETE | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (f == INVALID_HANDLE_VALUE)
        return false;
      const size_t bytes = sizeof(FILE_RENAME_INFO) + to.size() * sizeof(wchar_t);
      std::vector<uint8_t> buf(bytes, 0);
      FILE_RENAME_INFO* info = reinterpret_cast<FILE_RENAME_INFO*>(buf.data());
      info->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
      info->RootDirectory = nullptr;
      info->FileNameLength = (DWORD)(to.size() * sizeof(wchar_t));
      memcpy(info->FileName, to.c_str(), to.size() * sizeof(wchar_t));
      bool ok = SetFileInformationByHandle(f, FileRenameInfoEx, info, (DWORD)bytes) != 0;
      CloseHandle(f);
      return ok;
    }

    // from -> to, replacing it: MoveFileExW up to 10 times 100 ms apart, then once a POSIX rename. 0 or the error.
    DWORD Replace(std::wstring const& from, std::wstring const& to)
    {
      DWORD e = 0;
      for (int i = 0; i < RenameTries; ++i)
      {
        if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING))
          return 0;
        e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND)
          return e;
        if (i + 1 < RenameTries)
          Sleep(100);
      }
      return PosixReplace(from, to) ? 0 : e;
    }

    uint64_t RandomId()
    {
      uint64_t v = 0;
      if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&v), sizeof v, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0 || v == 0)
      {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        FILETIME ft;
        GetSystemTimeAsFileTime(&ft);
        v ^= (uint64_t)t.QuadPart * 0x9E3779B97F4A7C15ull ^ ((uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime) ^
          ((uint64_t)GetCurrentProcessId() << 17);
        if (v == 0)
          v = 1;
      }
      return v;
    }

    uint64_t NowFileTime()
    {
      FILETIME ft;
      GetSystemTimeAsFileTime(&ft);
      return (uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime;
    }

    std::string Mb(uint64_t bytes) { return Fmt("%.2f MB", bytes / 1048576.0); }

    // ---------------------------------------------------------------- progress.txt

    class Progress
    {
    public:
      explicit Progress(Env const& e) : m_E(e), m_Tmp(sb::Join(e.Out, L"progress.tmp")), m_Txt(sb::Join(e.Out, L"progress.txt")) {}
      // <bytes done> <bytes total> <bank i> <banks> <clips so far> <MB written> <bank short name>. The first line is
      // written at once; after it, a line only when 250 ms have gone by since the last one (others are dropped)
      void Set(uint64_t done, uint64_t total, int bank, int banks, uint32_t clips, uint64_t written, std::string const& name)
      {
        const double now = Seconds();   // (not GetTickCount64: its 16 ms steps could let a line through early)
        if (m_Any && now - m_Last < ProgressSeconds)
          return;
        m_Any = true;
        m_Last = now;
        std::string line = Fmt("%llu %llu %d %d %u %llu %s\n", (unsigned long long)done, (unsigned long long)total, bank, banks, clips,
          (unsigned long long)(written >> 20), name.empty() ? "-" : name.c_str());
        HANDLE f = CreateFileW(m_Tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE)
        {
          DWORD n = 0;
          bool ok = WriteFile(f, line.data(), (DWORD)line.size(), &n, nullptr) && n == line.size();
          CloseHandle(f);
          // one try: a reader holding progress.txt makes this one late, the next one goes
          if (ok)
            MoveFileExW(m_Tmp.c_str(), m_Txt.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
        if (m_E.ByHand)
          m_E.Console(line);
      }
    private:
      Env const& m_E;
      std::wstring m_Tmp, m_Txt;
      double m_Last = 0;
      bool m_Any = false;
    };

    // ---------------------------------------------------------------- one bank's pass

    struct Run
    {
      explicit Run(Env const& e) : E(e) {}
      Env const& E;
      gac::ClipsWriter Writer;
      decode::Clip Clip;
      std::vector<uint8_t> Kinds, Moving;
      uint32_t Serial = 0;
      bool Memory = false;                 // out of memory inside the stream (the run ends with "error memory")
      std::string Disk;                    // a write error ("" none: the run ends with "error disk")
      uint32_t DecodeFailed = 0, Decoded = 0, Curves = 0;
      uint64_t ValuesWritten = 0;
      std::vector<std::string> Warnings;
      void Warn(std::string const& s)
      {
        if (Warnings.size() < 1000)
          Warnings.push_back(s);
      }
    };

    bool IsAnimType(char const* t)
    {
      return strcmp(t, "RawAnimationAsset") == 0 || strcmp(t, "DctAnimationAsset") == 0 || strcmp(t, "VbrAnimationAsset") == 0 ||
        strcmp(t, "FrameAnimationAsset") == 0 || strcmp(t, "CurveAnimationAsset") == 0;
    }

    class BankVisitor : public gd::Visitor
    {
    public:
      BankVisitor(Run& r, rows::Bank& b) : m_R(r), m_B(b) {}
      uint64_t NotesSeen = 0;

      void Header(uint32_t, std::vector<gd::Export> const& exports) override
      {
        for (gd::Export const& x : exports)
        {
          std::array<uint8_t, 8> h;
          memcpy(h.data(), x.Hash, 8);
          m_B.Exports.emplace(x.Id, h);
        }
      }

      void Log(std::string const& line) override
      {
        if (NotesSeen++ < NotesLogged)
          m_R.E.Log(Fmt("note: bank %s: %s", m_B.Short.c_str(), line.c_str()));
      }

      bool OnObject(gd::Object const& o, std::string& why) override
      {
        try
        {
          return Object(o, why);
        }
        catch (std::bad_alloc const&)
        {
          m_R.Memory = true;
          why = "out of memory";
          return false;
        }
      }

    private:
      Run& m_R;
      rows::Bank& m_B;

      static void U16s(gd::ArrayView const& v, std::vector<uint16_t>& out)
      {
        out.resize(v.Count);
        for (uint32_t k = 0; k < v.Count; ++k)
          out[k] = v.U16At(k);
      }

      bool Object(gd::Object const& o, std::string& why)
      {
        char const* t = o.TypeName();
        if (strcmp(t, "ChannelToDofAsset") == 0)
        {
          gd::ArrayView v;
          std::vector<uint16_t> ids;
          if (o.Array("DofIds", v) && v.Is("UInt16"))
            U16s(v, ids);
          else
            m_R.Warn(Fmt("warning: bank %s: ChannelToDofAsset 0x%x has no DofIds the tools read", m_B.Short.c_str(), o.Id()));
          m_B.C2d.emplace(o.Id(), std::move(ids));
        }
        else if (strcmp(t, "RigAsset") == 0)
        {
          rows::Rig r;
          gd::ArrayView v;
          if (o.Array("DofIds", v) && v.Is("UInt16"))
            U16s(v, r.DofIds);
          if (o.Array("DofSetIdIndices", v) && v.Is("UInt16"))
            U16s(v, r.SetStarts);
          if (o.Array("RigDofSets", v) && v.Is("Guid"))
            for (uint32_t k = 0; k < v.Count; ++k)
              r.Sets.push_back(v.GuidIdAt(k));
          m_B.Rigs.push_back(std::move(r));
        }
        else if (strcmp(t, "LayoutAsset") == 0)
        {
          std::vector<rows::Slot> slots;
          gd::ArrayView v;
          // An element too small to hold its Name (a String: 16 bytes) names no slot. Without this a damaged type list
          // (a slot type of 0 bytes) lets a few bytes of data stand for up to 2^32 - 1 slots, and the whole reading
          // ended "error memory" for one bank's damage.
          if (o.Array("Slots", v) && v.Count && v.ElementSize < 16)
            m_R.Warn(Fmt("warning: bank %s: LayoutAsset 0x%x: its %u slots are %u bytes each, too small to hold a name: "
              "they aren't read", m_B.Short.c_str(), o.Id(), v.Count, v.ElementSize));
          else if (v.Count)
          {
            slots.resize(v.Count);
            for (uint32_t k = 0; k < v.Count; ++k)
            {
              gd::Object e;
              if (v.Element(k, e))
              {
                e.String("Name", slots[k].Name);
                e.U32("Type", slots[k].Type);
              }
            }
          }
          m_B.Layouts.emplace(o.Id(), std::move(slots));
        }
        else if (strcmp(t, "LayoutHierarchyAsset") == 0)
        {
          std::string name;
          o.String("__name", name);
          m_B.Hierarchies.emplace(o.Id(), name);
        }
        else if (strcmp(t, "ClipControllerAsset") == 0)
          Controller(o);
        else if (IsAnimType(t))
          return Anim(o, t, why);
        return true;
      }

      void Controller(gd::Object const& o)
      {
        rows::Controller c;
        c.Id = o.Id();
        o.String("__name", c.Name);
        auto need = [&](bool ok, char const* field)
        {
          if (!ok && c.Bad.empty())
            c.Bad = Fmt("its controller's field %s can't be read", field);
        };
        if (o.Has("Target"))
          need(o.GuidId("Target", c.Target), "Target");
        gd::ArrayView anims;
        if (o.Array("Anims", anims) && anims.Is("Guid"))
        {
          c.AnimCount = anims.Count;
          c.Anim = anims.Count ? anims.GuidIdAt(0) : 0;
        }
        else
          need(false, "Anims");
        need(o.F32("NumTicks", c.NumTicks), "NumTicks");
        need(o.F32("TickOffset", c.TickOffset), "TickOffset");
        need(o.F32("FPS", c.Fps), "FPS");
        need(o.F32("TimeScale", c.TimeScale), "TimeScale");
        need(o.F32("Distance", c.Distance), "Distance");
        need(o.U32("Modes", c.Modes), "Modes");
        if (c.AnimCount > 1)
          m_R.E.Log(Fmt("note: bank %s: controller 0x%x %s lists %u animations: the first is its row's", m_B.Short.c_str(), c.Id,
            c.Name.c_str(), c.AnimCount));
        if (!c.Bad.empty())
          m_R.Warn(Fmt("warning: bank %s: controller 0x%x %s: %s", m_B.Short.c_str(), c.Id, c.Name.c_str(), c.Bad.c_str()));
        m_B.Controllers.push_back(std::move(c));
      }

      bool Fail(rows::Anim& a, std::string const& why)
      {
        a.State = rows::AnimState::Failed;
        a.Why = why;
        ++m_R.DecodeFailed;
        if (m_R.DecodeFailed <= DecodeWarnings)
          m_R.Warn(Fmt("warning: %s 0x%x %s couldn't be decoded: %s", m_B.Short.c_str(), a.Id, a.Name.c_str(), why.c_str()));
        return true;
      }

      bool Anim(gd::Object const& o, char const* type, std::string& why)
      {
        ++m_B.AnimAssets;
        rows::Anim a;
        a.Id = o.Id();
        a.Serial = m_R.Serial++;
        o.U32("CodecType", a.Codec);
        o.String("__name", a.Name);
        o.U32("AnimId", a.AnimIdField);
        o.U16("EndFrame", a.EndFrame);
        o.F32("TrimOffset", a.TrimOffset);
        o.Bool("Cycle", a.Cycle);
        o.GuidId("ChannelToDofAsset", a.C2d);
        a.Fram = strcmp(type, "FrameAnimationAsset") == 0;
        if (strcmp(type, "CurveAnimationAsset") == 0)
        {
          gd::ArrayView k;
          a.Keys = o.Array("Keys", k) ? k.Count : 0;
          a.State = rows::AnimState::Curves;
          ++m_R.Curves;
        }
        else
        {
          uint32_t keys = 0;
          a.Keys = a.Fram ? 1 : (o.U32("NumKeys", keys) ? keys : 0);
          decode::Clip& c = m_R.Clip;
          std::string w;
          if (!decode::Any(o, c, w))
            Fail(a, w);
          else if (!Decoded(a, c, why))
            return false;   // out of memory or a write error: the run ends
        }
        if (!m_B.AnimAt.emplace(a.Id, (uint32_t)m_B.Anims.size()).second)
          m_R.Warn(Fmt("warning: bank %s holds animation id 0x%x twice: the first is used", m_B.Short.c_str(), a.Id));
        m_B.Anims.push_back(std::move(a));
        return true;
      }

      // a decoded clip: the checks the DLL's FromBlob makes too, then its blob
      bool Decoded(rows::Anim& a, decode::Clip const& c, std::string& why)
      {
        a.Keys = c.Keys;
        a.EndFrame = c.EndFrame;
        a.TrimOffset = c.TrimOffset;
        a.Cycle = c.Cycle;
        a.FloatsDropped = c.FloatsDropped;
        a.WorstQuat = c.WorstQuat;
        a.DofsWanted = c.DofsWanted;
        a.DofsExact = c.DofsExact;
        if (c.Notes & decode::NoteKeyOrder)
          return Fail(a, Fmt("its key times don't start at 0, rise and end on frame %u", (unsigned)c.EndFrame));
        if (c.KeyTimes.size() != c.Keys || c.Keys == 0)
          return Fail(a, Fmt("it has %zu key times for %u keys", c.KeyTimes.size(), c.Keys));
        for (size_t i = 0; i < c.Values.size(); ++i)
          if (!(std::fabs(c.Values[i]) <= MaxValue))
            return Fail(a, Fmt("its value %zu (%g) is too big for a turn or a move", i, (double)c.Values[i]));
        m_R.Kinds.resize(c.Channels.size());
        for (size_t k = 0; k < c.Channels.size(); ++k)
          m_R.Kinds[k] = c.Channels[k].Kind;
        std::string w;
        if (!m_R.Writer.Add(a.Serial, c.Keys, c.KeyTimes.data(), m_R.Kinds.data(), c.Channels.size(), c.Values.data(),
              a.DataOffset, a.DataBytes, a.DataCrc, m_R.Moving, w))
        {
          if (m_R.Writer.LastFault() == gac::Fault::Refused)
            return Fail(a, w);
          if (m_R.Writer.LastFault() == gac::Fault::Memory)
            m_R.Memory = true;
          else
            m_R.Disk = w;
          why = w;
          return false;
        }
        a.Channels.resize(c.Channels.size());
        for (size_t k = 0; k < c.Channels.size(); ++k)
          a.Channels[k] = rows::Channel{ c.Channels[k].DofIndex, c.Channels[k].Kind, m_R.Moving[k] };
        a.State = rows::AnimState::Decoded;
        ++m_R.Decoded;
        m_R.ValuesWritten += c.Values.size();
        return true;
      }
    };

    uint8_t FailKindOf(cas::Fail f)
    {
      switch (f)
      {
      case cas::Fail::Sharing: return rows::FailSharing;
      case cas::Fail::Missing: return rows::FailMissing;
      case cas::Fail::BlockKind: return rows::FailBlockKind;
      case cas::Fail::Sizes: return rows::FailSizes;
      case cas::Fail::Io: return rows::FailIo;
      case cas::Fail::None:
      case cas::Fail::Memory:
      case cas::Fail::Cancelled:
      default: return rows::FailOther;
      }
    }

    char const* FailWordOf(uint8_t k)
    {
      static char const* const w[] = { "none", "sharing", "missing", "blockkind", "sizes", "gd", "io", "other" };
      return k < 8 ? w[k] : "other";
    }

    // The game's banks as the superbundles list them, in the reading's order: the main bank, the other level banks
    // (by full name), then the rest by full name (case-insensitively).
    void Order(std::vector<sb::AntRes> const& list, std::vector<rows::Bank>& banks, std::string& note)
    {
      banks.clear();
      banks.reserve(list.size());
      for (sb::AntRes const& r : list)
      {
        rows::Bank b;
        b.Name = r.Name;
        b.Short = ShortOf(r.Name);
        b.Bundle = r.Bundle;
        memcpy(b.Sha1.data(), r.Sha.B, 20);
        b.Side = r.Patch ? 1 : 0;
        b.OriginalSize = r.OriginalSize;
        b.Status = r.OriginalSize > sb::StubBytes ? rows::BankRead : rows::BankStub;
        b.Level = r.OriginalSize > sb::StubBytes && LowerAscii(r.Bundle) == "win32/" + LowerAscii(r.Superbundle);
        banks.push_back(std::move(b));
      }
      size_t main = banks.size();
      for (size_t i = 0; i < banks.size(); ++i)
        if (banks[i].Level && (main == banks.size() || banks[i].OriginalSize > banks[main].OriginalSize))
          main = i;
      if (main < banks.size())
        banks[main].Main = true;
      std::stable_sort(banks.begin(), banks.end(), [](rows::Bank const& x, rows::Bank const& y)
      {
        int rx = x.Main ? 0 : x.Level ? 1 : 2, ry = y.Main ? 0 : y.Level ? 1 : 2;
        if (rx != ry)
          return rx < ry;
        return LowerAscii(x.Name) < LowerAscii(y.Name);
      });
      note.clear();
      for (rows::Bank const& b : banks)
        if (b.Level)
          note += Fmt("%s%s (%s, %llu bytes)", note.empty() ? "" : "; ", b.Name.c_str(), b.Main ? "the main bank" : "a level bank",
            (unsigned long long)b.OriginalSize);
      if (note.empty())
        note = "none: no bank is listed in its level's own bundle (no DOF map, no main bank)";
    }

    // every file a reading read: its stamp (path relative to the game folder when under it). Each is taken when the file
    // is added: right after it is read (toc, sb, cas.cat) or before (cas files), not at the end of the run, so a file
    // that changes while the reading runs shows as changed to the DLL's stamp check instead of being stamped as read.
    struct Stamps
    {
      struct File
      {
        std::wstring Path;
        bool Ok = false;
        uint64_t Size = 0, LastWrite = 0;
        DWORD Error = 0;
      };
      std::map<std::wstring, File> Files;   // lower-case path -> its stamp
      void Add(std::wstring const& p)
      {
        if (p.empty())
          return;
        std::wstring key = LowerW(p);
        if (Files.count(key))
          return;
        File f;
        f.Path = p;
        f.Ok = Stat(p, f.Size, f.LastWrite);
        f.Error = f.Ok ? 0 : GetLastError();
        Files.emplace(key, f);
      }
      uint32_t Write(gac::IndexWriter& w, std::wstring const& game, Env const& e) const
      {
        uint32_t n = 0;
        for (auto const& kv : Files)
        {
          File const& f = kv.second;
          if (!f.Ok)
          {
            // (relative to the game folder, as the stamp's own path: the DLL copies this line into CT.log)
            e.Log(Fmt("warning: %s couldn't be stamped (error %lu): it isn't in the list's stamps",
              sb::ShowPath(f.Path, game).c_str(), f.Error));
            continue;
          }
          w.Stamp(sb::Relative(f.Path, game), f.Size, f.LastWrite);
          ++n;
        }
        return n;
      }
    };

    std::string DataRootText(Env const& e, sb::Roots const& r)
    {
      if (e.Data.empty())
        return std::string();
      return sb::Relative(r.Root, r.Game);
    }

    // The superbundles' list, or the run's error (sharing / nobanks).
    bool List(Env const& e, sb::Roots const& roots, std::vector<sb::AntRes>& list, std::vector<std::wstring>& files, int& code)
    {
      std::vector<std::string> skipped;
      std::string why;
      bool sharing = false;
      if (!sb::ListAntRes(roots, list, files, skipped, why, &sharing))
      {
        code = Error(e, sharing ? "sharing" : "nobanks", "the game's file lists couldn't be read: " + why);
        return false;
      }
      for (auto const& s : skipped)
        e.Log("skipped: " + s);
      return true;
    }

    // ---------------------------------------------------------------- build

    struct Paths
    {
      std::wstring ClipsTmp, ClipsBin, IndexTmp, IndexBin;
      explicit Paths(std::wstring const& out)
        : ClipsTmp(sb::Join(out, L"clips.tmp")), ClipsBin(sb::Join(out, L"clips.bin")), IndexTmp(sb::Join(out, L"index.tmp")),
          IndexBin(sb::Join(out, L"index.bin")) {}
    };

    // Keep-old (design 4.9): a valid list made before, of the same banks (names and sha1s), with fewer failed banks.
    bool KeepOld(Paths const& p, std::vector<rows::Bank> const& banks, uint32_t failedNow, std::string& note)
    {
      gac::Index old;
      std::string why;
      gac::Outcome o;
      if (!old.Load(p.IndexBin, why, o))
      {
        note = "no list made before is usable (" + why + ")";
        return false;
      }
      gaf::ClipsHeader ch;
      if (!gac::CheckClips(p.ClipsBin, old.Header(), ch, why, o))
      {
        note = "the list made before has no usable clips.bin (" + why + ")";
        return false;
      }
      std::map<std::string, std::array<uint8_t, 20>> now;
      for (rows::Bank const& b : banks)
        now[b.Name] = b.Sha1;
      if (old.BankCount() != now.size())
      {
        note = Fmt("the list made before has %u banks, this reading %zu", old.BankCount(), now.size());
        return false;
      }
      uint32_t failedBefore = 0;
      for (uint32_t i = 0; i < old.BankCount(); ++i)
      {
        gaf::BankRec const& b = old.Bank(i);
        auto it = now.find(old.Str(b.Name));
        if (it == now.end() || memcmp(it->second.data(), b.Sha1, 20) != 0)
        {
          note = Fmt("the list made before is of other banks (%s)", old.Str(b.Name));
          return false;
        }
        failedBefore += b.Status == rows::BankFailed;
      }
      note = Fmt("the list made before has %u failed banks, this reading %u", failedBefore, failedNow);
      return failedBefore < failedNow;
    }

    int BuildBody(Env const& e, sb::Roots const& roots, Run& R, Paths const& paths, Progress& P)
    {
      const double t0 = Seconds();

      // ---- the superbundles
      std::vector<sb::AntRes> list;
      std::vector<std::wstring> sbFiles;
      int code = 0;
      if (!List(e, roots, list, sbFiles, code))
        return code;
      Stamps stamps;   // (each stamp taken as its file is read: see Stamps)
      for (auto const& f : sbFiles)
        stamps.Add(f);
      std::vector<rows::Bank> banks;
      std::string levels;
      Order(list, banks, levels);
      std::vector<cas::Sha1> wanted;
      uint64_t total = 0;
      int dataBanks = 0;
      for (size_t i = 0; i < banks.size(); ++i)
        if (banks[i].Status == rows::BankRead)
        {
          cas::Sha1 s;
          memcpy(s.B, banks[i].Sha1.data(), 20);
          wanted.push_back(s);
          total += banks[i].OriginalSize;
          ++dataBanks;
        }
      e.Log(Fmt("superbundles: %zu toc and sb files read; %zu animation banks listed, %d with data (%llu bytes), %zu stubs",
        sbFiles.size(), banks.size(), dataBanks, (unsigned long long)total, banks.size() - (size_t)dataBanks));
      e.Log("level banks: " + levels);
      // the first line, once the banks are known (design 4.1: "0 0 0 <banks> 0 0 -" during the superbundle pass): the
      // DLL takes the bank count from it, also when every bank is then refused at once
      P.Set(0, 0, 0, dataBanks, 0, 0, "-");
      if (dataBanks == 0)
        return Error(e, "nobanks", "the game's file lists name no animation bank with data");

      // ---- the catalogs
      cas::Catalog cat;
      std::string why;
      bool sharing = false;
      if (!cat.Load(roots, wanted, why, &sharing))
        return Error(e, sharing ? "sharing" : "nobanks", "the game's catalogs couldn't be read: " + why);
      for (auto const& f : cat.FilesRead())
        stamps.Add(f);
      e.Log(Fmt("catalogs: %zu cas.cat files read; %zu full entries and %zu patch deltas kept", cat.FilesRead().size(),
        cat.FullCount(), cat.DeltaCount()));

      // ---- clips.tmp
      const uint64_t buildId = RandomId();
      if (!R.Writer.Open(paths.ClipsTmp, buildId, why))
        return Error(e, R.Writer.LastFault() == gac::Fault::Memory ? "memory" : "disk", why);

      // ---- every bank with data, in order (each bank's cas files stamped before it is read)
      uint64_t done = 0;
      int index = 0, read = 0, failed = 0, bySharing = 0;
      for (rows::Bank& b : banks)
      {
        if (b.Status != rows::BankRead)
          continue;
        ++index;
        cas::Sha1 sha;
        memcpy(sha.B, b.Sha1.data(), 20);
        {
          cas::Place place;
          cas::Sha1 base, delta;
          if (cat.Full(sha, place))
            stamps.Add(place.File);
          else if (cat.Delta(sha, base, delta))
          {
            if (cat.Full(base, place))
              stamps.Add(place.File);
            if (cat.Full(delta, place))
              stamps.Add(place.File);
          }
        }
        P.Set(done, total, index, dataBanks, R.Writer.Blobs(), R.Writer.Bytes(), b.Short);
        const double b0 = Seconds();
        BankVisitor v(R, b);
        gd::Stream s(v);
        uint64_t fed = 0;
        bool past = false, streamFailed = false;
        std::string sw;
        cas::Sink sink = [&](uint8_t const* d, size_t n) -> bool
        {
          // a damaged entry never sends more than its superbundle's originalSize into the stream
          if ((uint64_t)n > b.OriginalSize - fed)
          {
            past = true;
            return false;
          }
          fed += n;
          if (!s.Feed(d, n, sw))
          {
            streamFailed = true;
            return false;
          }
          P.Set(done + fed, total, index, dataBanks, R.Writer.Blobs(), R.Writer.Bytes(), b.Short);
          return true;
        };
        cas::Fail fail = cas::Fail::None;
        std::string rw;
        bool ok = cas::Rebuild(cat, sha, b.OriginalSize, sink, fail, rw);
        if (R.Memory || fail == cas::Fail::Memory)
          throw std::bad_alloc();
        if (!R.Disk.empty())
        {
          R.Writer.Abandon();
          return Error(e, "disk", R.Disk);
        }
        if (!ok)
        {
          b.Status = rows::BankFailed;
          if (past)
          {
            b.Fail = rows::FailSizes;
            b.Why = Fmt("its data runs past the %llu bytes its superbundle says", (unsigned long long)b.OriginalSize);
          }
          else if (streamFailed)
          {
            b.Fail = rows::FailGd;
            b.Why = sw;
          }
          else
          {
            b.Fail = FailKindOf(fail);
            b.Why = rw;
          }
        }
        else if (!s.Finish(sw))
        {
          b.Status = rows::BankFailed;
          b.Fail = rows::FailGd;
          b.Why = sw;
        }
        b.ReadMs = (uint32_t)std::min(1000.0 * (Seconds() - b0), 4.0e9);
        done += b.OriginalSize;
        gd::StreamStats const& st = s.Stats();
        if (b.Status == rows::BankFailed)
        {
          ++failed;
          bySharing += b.Fail == rows::FailSharing;
          e.Log(Fmt("warning: bank %d of %d, %s, couldn't be read (%s): %s", index, dataBanks, b.Name.c_str(), FailWordOf(b.Fail),
            b.Why.c_str()));
        }
        else
        {
          ++read;
          e.Log(Fmt("bank %d of %d, %s: %llu bytes in %u ms (%s, packaging %u, %llu blocks, largest %llu B): %zu controllers, %u "
            "animations%s", index, dataBanks, b.Short.c_str(), (unsigned long long)b.OriginalSize, b.ReadMs,
            st.Little ? "little-endian" : "big-endian", st.Packaging, (unsigned long long)st.Blocks,
            (unsigned long long)st.LargestBlock, b.Controllers.size(), b.AnimAssets,
            st.CountMismatches ? Fmt(", %llu arrays or strings whose two counts differ", (unsigned long long)st.CountMismatches).c_str() : ""));
        }
        P.Set(done, total, index, dataBanks, R.Writer.Blobs(), R.Writer.Bytes(), b.Short);
      }
      for (auto const& w : R.Warnings)
        e.Log(w);
      if (R.DecodeFailed > DecodeWarnings)
        e.Log(Fmt("warning: %u more clips couldn't be decoded", R.DecodeFailed - (uint32_t)DecodeWarnings));
      e.Log(Fmt("banks: %d read, %d failed (%d by sharing); animations: %u decoded, %u curves (not read), %u couldn't be "
        "decoded; %u blobs, %llu values", read, failed, bySharing, R.Decoded, R.Curves, R.DecodeFailed, R.Writer.Blobs(),
        (unsigned long long)R.ValuesWritten));

      // ---- no bank read: the list made before stays
      if (read == 0)
      {
        R.Writer.Abandon();
        if (bySharing == failed)
          return Error(e, "sharing", Fmt("Windows refused all %d of the game's animation banks (another program has their files "
            "open without sharing)", failed));
        std::string first;
        for (rows::Bank const& b : banks)
          if (b.Status == rows::BankFailed)
          {
            first = b.Short + ": " + b.Why;
            break;
          }
        return Error(e, "nobanks", Fmt("all %d failed; the first, %s", failed, first.c_str()));
      }

      // ---- clips.tmp's header
      uint64_t clipsBytes = 0;
      if (!R.Writer.Close(clipsBytes, why))
      {
        R.Writer.Abandon();
        return Error(e, R.Writer.LastFault() == gac::Fault::Memory ? "memory" : "disk", why);
      }

      // ---- keep-old
      if (failed > 0)
      {
        std::string note;
        bool keep = KeepOld(paths, banks, (uint32_t)failed, note);
        e.Log("keep-old: " + note + (keep ? ": it is kept" : ": this reading replaces it"));
        if (keep)
        {
          R.Writer.Abandon();
          DeleteFileW(paths.IndexTmp.c_str());
          std::string line = Fmt("%s kept %d %d", ResultMagic, failed, bySharing);
          e.Log(line);
          if (!e.Result(line))
            e.Error("result.txt couldn't be written\n");
          if (e.ByHand)
            e.Console(line + "\n");
          return 0;
        }
      }

      // ---- the end of the run: the rows, index.tmp
      gac::IndexWriter w;
      rows::Summary sum;
      std::vector<std::string> log, warnings;
      rows::Finish(banks, w, sum, log, warnings);
      for (auto const& l : log)
        e.Log(l);
      for (auto const& l : warnings)
        e.Log(l);
      const uint32_t stampCount = stamps.Write(w, roots.Game, e);
      gaf::IndexHeader base = {};
      base.DecoderVersion = gaf::DecoderVersion;
      base.BuildId = buildId;
      base.ClipsBytes = clipsBytes;
      base.MadeAt = NowFileTime();
      base.DataRoot = w.String(DataRootText(e, roots));
      base.ToolsVersion = w.String(ToolsVersion);
      gac::Outcome io;
      if (!w.Write(paths.IndexTmp, base, why, io))
      {
        R.Writer.Abandon();
        DeleteFileW(paths.IndexTmp.c_str());
        return Error(e, io.Code == gac::Fault::Memory ? "memory" : io.Code == gac::Fault::Refused || io.Code == gac::Fault::Internal
          ? "internal" : "disk", why);
      }
      uint64_t indexBytes = 0, dummy = 0;
      Stat(paths.IndexTmp, indexBytes, dummy);
      {
        std::string codecs;
        for (auto const& kv : sum.PlayableByCodec)
          codecs += Fmt("%s%s %u", codecs.empty() ? "" : ", ", CodecWord(kv.first).c_str(), kv.second);
        e.Log(Fmt("rows: %u: playable %u (%s); not yet curves %u, no data %u, bank failed %u, decode failed %u, unnamed %u, "
          "empty %u", sum.Rows, sum.Playable, codecs.c_str(), sum.ByStatus[gaf::StatusNotYetCurv], sum.ByStatus[gaf::StatusNoData],
          sum.ByStatus[gaf::StatusBankFailed], sum.ByStatus[gaf::StatusDecodeFailed], sum.ByStatus[gaf::StatusUnnamed],
          sum.ByStatus[gaf::StatusEmpty]));
        e.Log(Fmt("kinds: additive %u, loop flag %u, odd time scale %u, ticks trim %u, ticks other %u, travels %u, single pose %u; "
          "%u names on more than one row (%u rows); %u lists; %u joint and slot names; %u stamps",
          sum.Additive, sum.LoopFlag, sum.OddTimeScale, sum.TicksTrim, sum.TicksOther, sum.Travels, sum.SinglePose,
          sum.DuplicateNames, sum.DuplicateRows, sum.Lists, w.NameCount(), stampCount));
      }

      // ---- the renames: clips.bin, then index.bin
      DWORD err = Replace(paths.ClipsTmp, paths.ClipsBin);
      if (err)
      {
        R.Writer.Abandon();
        DeleteFileW(paths.IndexTmp.c_str());
        return Error(e, "disk", Fmt("clips.bin couldn't be replaced (error %lu)", err));
      }
      err = Replace(paths.IndexTmp, paths.IndexBin);
      if (err)
      {
        DeleteFileW(paths.IndexTmp.c_str());
        return Error(e, "disk", Fmt("index.bin couldn't be replaced (error %lu)", err));
      }
      P.Set(total, total, index, dataBanks, R.Writer.Blobs(), clipsBytes, "-");

      PROCESS_MEMORY_COUNTERS pmc = {};
      pmc.cb = sizeof pmc;
      GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc);
      const double seconds = Seconds() - t0;
      e.Log(Fmt("clips.bin %llu bytes (%u blobs), index.bin %llu bytes, BuildId %016llX; %.2f s; peak commit %s, peak working set %s",
        (unsigned long long)clipsBytes, R.Writer.Blobs(), (unsigned long long)indexBytes, (unsigned long long)buildId, seconds,
        Mb(pmc.PeakPagefileUsage).c_str(), Mb(pmc.PeakWorkingSetSize).c_str()));
      std::string line = Fmt("%s ok %u %u %llu %.2f %d %d %d", ResultMagic, sum.Rows, sum.Playable, (unsigned long long)clipsBytes,
        seconds, read, failed, bySharing);
      e.Log(line);
      if (!e.Result(line))
        e.Error("result.txt couldn't be written\n");
      if (e.ByHand)
        e.Console(Fmt("Done: %u clips listed (%u playable), %s; %d banks read, %d failed (%d refused while the game runs), %.1f s.\n",
          sum.Rows, sum.Playable, Mb(clipsBytes).c_str(), read, failed, bySharing, seconds));
      return 0;
    }

    // ---------------------------------------------------------------- check

    // index.bin again, with fresh stamps and the data root (strings, names and lists copied; the same BuildId)
    bool Rewrite(gac::Index const& old, Stamps const& stamps, std::string const& dataRoot, std::wstring const& game,
      std::wstring const& tmp, Env const& e, std::string& why, gac::Outcome& o)
    {
      gac::IndexWriter w;
      auto str = [&](uint32_t at) { return at == gaf::NoString ? gaf::NoString : w.String(old.Str(at)); };
      for (uint32_t i = 0; i < old.BankCount(); ++i)
      {
        gaf::BankRec b = old.Bank(i);
        b.Name = str(b.Name);
        b.Bundle = str(b.Bundle);
        b.Why = str(b.Why);
        w.Bank(b);
      }
      std::map<std::pair<uint32_t, uint32_t>, uint32_t> lists;
      std::vector<uint16_t> entries;
      for (uint32_t i = 0; i < old.RowCount(); ++i)
      {
        gaf::RowRec r = old.Row(i);
        r.Name = str(r.Name);
        r.Controller = str(r.Controller);
        r.Target = str(r.Target);
        r.Why = str(r.Why);
        if (r.ListCount)
        {
          auto key = std::make_pair(r.ListStart, (uint32_t)r.ListCount);
          auto it = lists.find(key);
          if (it == lists.end())
          {
            uint16_t const* l = old.List(r);
            entries.clear();
            for (uint32_t k = 0; l && k < r.ListCount; ++k)
            {
              const uint16_t id = l[k] & gaf::NameMask, role = l[k] & gaf::RoleMask;
              entries.push_back(id == gaf::NameUnnamed ? l[k] : (uint16_t)(role | (w.Name(old.Name(id)) & gaf::NameMask)));
            }
            it = lists.emplace(key, w.List(entries)).first;
          }
          r.ListStart = it->second;
        }
        w.Row(r);
      }
      stamps.Write(w, game, e);
      gaf::IndexHeader base = old.Header();
      base.DataRoot = w.String(dataRoot);
      base.ToolsVersion = w.String(old.Str(old.Header().ToolsVersion));
      return w.Write(tmp, base, why, o);
    }

    int CheckBody(Env const& e, sb::Roots const& roots, Paths const& paths, Progress& P)
    {
      std::vector<sb::AntRes> list;
      std::vector<std::wstring> sbFiles;
      int code = 0;
      if (!List(e, roots, list, sbFiles, code))
        return code;
      std::vector<rows::Bank> banks;
      std::string levels;
      Order(list, banks, levels);
      int dataBanks = 0;
      for (auto const& b : banks)
        dataBanks += b.Status == rows::BankRead;
      P.Set(0, 0, 0, dataBanks, 0, 0, "-");
      gac::Index old;
      std::string why;
      gac::Outcome o;
      if (!old.Load(paths.IndexBin, why, o))
        return Error(e, "internal", "index.bin couldn't be checked: " + why);

      // each bank's res sha1, against the list's (a bank only in one of them counts too)
      std::map<std::string, std::array<uint8_t, 20>> now;
      for (rows::Bank const& b : banks)
        now[b.Name] = b.Sha1;
      std::set<std::string> seen;
      std::vector<std::string> changed;
      for (uint32_t i = 0; i < old.BankCount(); ++i)
      {
        gaf::BankRec const& b = old.Bank(i);
        std::string name = old.Str(b.Name);
        seen.insert(name);
        auto it = now.find(name);
        if (it == now.end() || memcmp(it->second.data(), b.Sha1, 20) != 0)
          changed.push_back(ShortOf(name));
      }
      for (rows::Bank const& b : banks)
        if (!seen.count(b.Name))
          changed.push_back(b.Short);
      e.Log(Fmt("check: %zu banks listed now, %u in the list; %zu differ", banks.size(), old.BankCount(), changed.size()));
      if (!changed.empty())
      {
        std::string names;
        for (auto const& n : changed)
          names += " " + n;
        std::string line = Fmt("%s changed %zu%s", ResultMagic, changed.size(), names.c_str());
        e.Log(line);
        if (!e.Result(line))
          e.Error("result.txt couldn't be written\n");
        return 0;
      }

      // the same banks: index.bin with fresh stamps (the old ones' files, and the superbundles read now)
      Stamps stamps;
      for (uint32_t i = 0; i < old.StampCount(); ++i)
      {
        std::wstring p = sb::Wide(old.Str(old.Stamp(i).Path));
        if (!p.empty())
          stamps.Add(sb::IsAbsolute(p) ? p : sb::Join(roots.Game, p));
      }
      for (auto const& f : sbFiles)
        stamps.Add(f);
      if (!Rewrite(old, stamps, DataRootText(e, roots), roots.Game, paths.IndexTmp, e, why, o))
      {
        DeleteFileW(paths.IndexTmp.c_str());
        return Error(e, o.Code == gac::Fault::Memory ? "memory" : o.Code == gac::Fault::Refused || o.Code == gac::Fault::Internal
          ? "internal" : "disk", why);
      }
      DWORD err = Replace(paths.IndexTmp, paths.IndexBin);
      if (err)
      {
        DeleteFileW(paths.IndexTmp.c_str());
        return Error(e, "disk", Fmt("index.bin couldn't be replaced (error %lu)", err));
      }
      std::string line = Fmt("%s same", ResultMagic);
      e.Log(line);
      if (!e.Result(line))
        e.Error("result.txt couldn't be written\n");
      return 0;
    }
  }

  int Build(Env const& e, sb::Roots const& roots)
  {
    Paths paths(e.Out);
    std::unique_ptr<Run> R;
    try
    {
      R.reset(new Run(e));
      Progress P(e);
      return BuildBody(e, roots, *R, paths, P);
    }
    catch (std::bad_alloc const&)
    {
      if (R)
        R->Writer.Abandon();
      DeleteFileW(paths.IndexTmp.c_str());
      return Error(e, "memory", "out of memory");
    }
    catch (std::exception const& x)
    {
      if (R)
        R->Writer.Abandon();
      DeleteFileW(paths.IndexTmp.c_str());
      return Error(e, "internal", std::string("an internal error: ") + x.what());
    }
  }

  int Check(Env const& e, sb::Roots const& roots)
  {
    Paths paths(e.Out);
    try
    {
      Progress P(e);
      return CheckBody(e, roots, paths, P);
    }
    catch (std::bad_alloc const&)
    {
      DeleteFileW(paths.IndexTmp.c_str());
      return Error(e, "memory", "out of memory");
    }
    catch (std::exception const& x)
    {
      DeleteFileW(paths.IndexTmp.c_str());
      return Error(e, "internal", std::string("an internal error: ") + x.what());
    }
  }
}
