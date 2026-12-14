// GameAnimsHelper: cas catalogs, blocks and the streamed patch-delta rebuild. See Cas.h.
#include "Cas.h"
#include "Sb.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "../CT_MirrorsEdge/ufbx/ufbx.h"
#include <algorithm>
#include <cstring>
#include <new>
#include <set>

namespace cas
{
  namespace
  {
    uint32_t Le32(uint8_t const* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
    uint32_t Be32(uint8_t const* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3]; }
    uint16_t Be16(uint8_t const* p) { return (uint16_t)((unsigned)p[0] << 8 | (unsigned)p[1]); }

    const size_t ReadBufferBytes = 1u << 20;    // the one read buffer: whole for a full entry, halves for base and delta
  }

  // ---------------------------------------------------------------- Sha1

  bool Sha1::operator==(Sha1 const& o) const { return memcmp(B, o.B, 20) == 0; }
  bool Sha1::operator<(Sha1 const& o) const { return memcmp(B, o.B, 20) < 0; }

  std::string Sha1::Hex() const
  {
    static const char x[] = "0123456789abcdef";
    std::string s(40, '0');
    for (int i = 0; i < 20; ++i)
    {
      s[2 * i] = x[B[i] >> 4];
      s[2 * i + 1] = x[B[i] & 15];
    }
    return s;
  }

  char const* FailWord(Fail f)
  {
    switch (f)
    {
    case Fail::None: return "none";
    case Fail::Sharing: return "sharing";
    case Fail::Missing: return "missing";
    case Fail::BlockKind: return "blockkind";
    case Fail::Sizes: return "sizes";
    case Fail::Io: return "io";
    case Fail::Memory: return "memory";
    case Fail::Cancelled: return "cancelled";
    }
    return "?";
  }

  // ---------------------------------------------------------------- Catalog

  namespace
  {
    struct CatImage
    {
      std::unique_ptr<sb::MappedFile> File;
      std::wstring Folder;
      uint8_t Side = 0;                       // 0 Data, 1 Patch
      uint8_t const* Entries = nullptr;       // Count x 36 B: sha1, offset, size, unknown, cas number
      uint8_t const* Deltas = nullptr;        // DeltaCount x 60 B: result, base, delta
      uint32_t Count = 0, DeltaCount = 0;
    };
  }

  std::string Catalog::Show(std::wstring const& file) const { return sb::Relative(file, m_Root); }

  bool Catalog::Load(sb::Roots const& r, std::vector<Sha1> const& wanted, std::string& why, bool* sharing)
  {
    m_Root = r.Root;
    m_CasFiles.clear();
    m_FilesRead.clear();
    m_Full.clear();
    m_Delta.clear();
    std::vector<CatImage> cats;
    for (int side = 0; side < 2; ++side)
    {
      std::wstring const& dir = side ? r.PatchSide : r.DataSide;
      if (dir.empty())
        continue;
      std::wstring gc = sb::Join(dir, L"gameconfigurations");
      for (auto const& pkg : sb::ListDir(gc, true))
      {
        std::wstring folder = sb::Join(gc, pkg), path = sb::Join(folder, L"cas.cat");
        if (!sb::IsFile(path))
          continue;
        CatImage c;
        c.File.reset(new sb::MappedFile);
        c.Folder = folder;
        c.Side = (uint8_t)side;
        std::string w;
        if (!c.File->Open(path, w, sharing))
        {
          why = sb::Fmt("its file %s %s", Show(path).c_str(), w.c_str());
          return false;
        }
        m_FilesRead.push_back(path);
        uint8_t const* d = c.File->Data();
        size_t n = c.File->Size();
        size_t o = (n >= 4 && d[0] == 0x00 && d[1] == 0xD1 && d[2] == 0xCE && d[3] == 0x01) ? sb::DbHeaderBytes : 0;
        if (n < o + 24)
        {
          why = sb::Fmt("its file %s is cut short (%zu bytes)", Show(path).c_str(), n);
          return false;
        }
        if (memcmp(d + o, "NyanNyanNyanNyan", 16) != 0)
        {
          why = sb::Fmt("its file %s isn't a catalog (no NyanNyanNyanNyan at 0x%zX)", Show(path).c_str(), o);
          return false;
        }
        c.Count = Le32(d + o + 16);
        c.DeltaCount = Le32(d + o + 20);
        uint64_t need = (uint64_t)o + 24 + 36ull * c.Count + 60ull * c.DeltaCount;
        if (need > n)
        {
          why = sb::Fmt("its file %s is cut short: its %u entries and %u patches need %llu bytes, it has %zu",
            Show(path).c_str(), c.Count, c.DeltaCount, (unsigned long long)need, n);
          return false;
        }
        if (need < n)
        {
          why = sb::Fmt("its file %s has %llu bytes after its %u entries and %u patches", Show(path).c_str(),
            (unsigned long long)(n - need), c.Count, c.DeltaCount);
          return false;
        }
        c.Entries = d + o + 24;
        c.Deltas = c.Entries + 36ull * c.Count;
        cats.push_back(std::move(c));
      }
    }
    if (cats.empty())
    {
      why = "no cas.cat was found under Data or Patch";
      return false;
    }

    std::set<Sha1> want(wanted.begin(), wanted.end());
    for (auto const& c : cats)
      for (uint32_t i = 0; i < c.DeltaCount; ++i)
      {
        uint8_t const* p = c.Deltas + 60ull * i;
        Sha1 res;
        memcpy(res.B, p, 20);
        if (!want.count(res))
          continue;
        auto it = m_Delta.find(res);
        if (it != m_Delta.end() && !(c.Side == 1 && it->second.Side == 0))
          continue;   // Patch over Data; on one side the first stays
        DeltaRec d;
        memcpy(d.Base.B, p + 20, 20);
        memcpy(d.Delta.B, p + 40, 20);
        d.Side = c.Side;
        m_Delta[res] = d;
      }

    std::set<Sha1> need = want;
    for (auto const& d : m_Delta)
    {
      need.insert(d.second.Base);
      need.insert(d.second.Delta);
    }
    std::map<std::wstring, uint32_t> ids;
    for (auto const& c : cats)
      for (uint32_t i = 0; i < c.Count; ++i)
      {
        uint8_t const* p = c.Entries + 36ull * i;
        Sha1 s;
        memcpy(s.B, p, 20);
        if (!need.count(s))
          continue;
        auto it = m_Full.find(s);
        if (it != m_Full.end() && !(c.Side == 1 && it->second.Side == 0))
          continue;
        wchar_t name[32];
        swprintf(name, 32, L"cas_%02u.cas", Le32(p + 32));
        std::wstring file = sb::Join(c.Folder, name);
        auto f = ids.find(file);
        uint32_t id;
        if (f == ids.end())
        {
          id = (uint32_t)m_CasFiles.size();
          m_CasFiles.push_back(file);
          ids[file] = id;
        }
        else
          id = f->second;
        FullRec rec;
        rec.File = id;
        rec.Offset = Le32(p + 20);
        rec.Size = Le32(p + 24);
        rec.Side = c.Side;
        m_Full[s] = rec;
      }
    return true;
  }

  bool Catalog::Full(Sha1 const& s, Place& at) const
  {
    auto it = m_Full.find(s);
    if (it == m_Full.end())
      return false;
    at.File = m_CasFiles[it->second.File];
    at.Offset = it->second.Offset;
    at.Size = it->second.Size;
    return true;
  }

  bool Catalog::Delta(Sha1 const& s, Sha1& base, Sha1& delta) const
  {
    auto it = m_Delta.find(s);
    if (it == m_Delta.end())
      return false;
    base = it->second.Base;
    delta = it->second.Delta;
    return true;
  }

  // ---------------------------------------------------------------- LZ4 and zlib

  namespace detail
  {
    char const* Lz4Text(Lz4Error e)
    {
      switch (e)
      {
      case Lz4Ok: return "read";
      case Lz4InputEnds: return "its input ends inside a sequence";
      case Lz4ZeroOffset: return "a match offset of 0";
      case Lz4FarOffset: return "a match offset past its output so far";
      case Lz4OutputOver: return "its output runs past its size";
      case Lz4OutputShort: return "its output ends short of its size";
      }
      return "?";
    }

    // The LZ4 block format: sequences of {token; literal length 15 + 255-runs; literals; u16 LE offset; match length
    // (low nibble + 4) 15 + 255-runs}. The last sequence has literals only: the block ends when its input does.
    Lz4Error Lz4Block(uint8_t const* src, size_t n, uint8_t* dst, size_t cap, size_t& at)
    {
      size_t p = 0, o = 0;
      at = 0;
      while (p < n)
      {
        at = p;
        unsigned token = src[p++];
        size_t lit = token >> 4;
        if (lit == 15)
          for (;;)
          {
            if (p >= n)
              return Lz4InputEnds;
            uint8_t b = src[p++];
            lit += b;
            if (b != 255)
              break;
          }
        if (lit > n - p)
          return Lz4InputEnds;
        if (lit > cap - o)
          return Lz4OutputOver;
        if (lit)
          memcpy(dst + o, src + p, lit);
        o += lit;
        p += lit;
        if (p >= n)
          break;   // literals only: the end
        if (n - p < 2)
          return Lz4InputEnds;
        size_t off = (size_t)src[p] | (size_t)src[p + 1] << 8;
        p += 2;
        size_t len = token & 15;
        if (len == 15)
          for (;;)
          {
            if (p >= n)
              return Lz4InputEnds;
            uint8_t b = src[p++];
            len += b;
            if (b != 255)
              break;
          }
        len += 4;
        if (off == 0)
          return Lz4ZeroOffset;
        if (off > o)
          return Lz4FarOffset;
        if (len > cap - o)
          return Lz4OutputOver;
        uint8_t* d = dst + o;
        uint8_t const* s = d - off;
        if (off >= len)
          memcpy(d, s, len);
        else
          for (size_t i = 0; i < len; ++i)   // overlapping: byte by byte
            d[i] = s[i];
        o += len;
      }
      if (o != cap)
        return Lz4OutputShort;
      return Lz4Ok;
    }

    Inflater::Inflater() : m_Retain(nullptr)
    {
      ufbx_inflate_retain* r = new ufbx_inflate_retain;
      r->initialized = false;
      m_Retain = r;
    }

    Inflater::~Inflater() { delete (ufbx_inflate_retain*)m_Retain; }

    ptrdiff_t Inflater::Run(uint8_t const* src, size_t srcBytes, uint8_t* dst, size_t dstBytes)
    {
      ufbx_inflate_input in;
      memset(&in, 0, sizeof in);
      in.total_size = srcBytes;
      in.data = src;
      in.data_size = srcBytes;
      return ufbx_inflate(dst, dstBytes, &in, (ufbx_inflate_retain*)m_Retain);
    }
  }

  // ---------------------------------------------------------------- the mapped reads

  namespace
  {
    size_t Granularity()
    {
      static size_t g = 0;
      if (!g)
      {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        g = si.dwAllocationGranularity ? si.dwAllocationGranularity : 65536;
      }
      return g;
    }

    // EXCEPTION_IN_PAGE_ERROR only (its NTSTATUS is ExceptionInformation[2]); any other exception goes on as it would
    int InPageFilter(EXCEPTION_POINTERS const* e, DWORD* status)
    {
      EXCEPTION_RECORD const* r = e->ExceptionRecord;
      if (r->ExceptionCode != EXCEPTION_IN_PAGE_ERROR)
        return EXCEPTION_CONTINUE_SEARCH;
      *status = r->NumberParameters >= 3 ? (DWORD)r->ExceptionInformation[2] : 0;
      return EXCEPTION_EXECUTE_HANDLER;
    }

    // n bytes out of a mapped view; false when a page couldn't be read in (a disk error, a file on a drive that went
    // away). No C++ object here: __try / __except needs a frame with nothing to unwind (/EHsc).
    bool CopyFromView(uint8_t* dst, uint8_t const* src, size_t n, DWORD* status)
    {
      __try
      {
        memcpy(dst, src, n);
        return true;
      }
      __except (InPageFilter(GetExceptionInformation(), status))
      {
        return false;
      }
    }

    // an in-page error's NTSTATUS as the Win32 error a ReadFile of that page would have given (ERROR_READ_FAULT if none)
    DWORD Win32Of(DWORD status)
    {
      typedef ULONG(WINAPI* NtToDos)(LONG);
      static NtToDos f = reinterpret_cast<NtToDos>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlNtStatusToDosError"));
      DWORD e = f && status ? (DWORD)f((LONG)status) : 0;
      return e && e != ERROR_MR_MID_NOT_FOUND ? e : ERROR_READ_FAULT;
    }
  }

  namespace detail
  {
    ReadCounts& Counts()
    {
      static ReadCounts c;
      return c;
    }

    void MappedRange::SetWindow(size_t bytes)
    {
      size_t g = Granularity();
      m_Window = bytes < g ? g : (bytes + g - 1) / g * g;
    }

    MappedRange::Result MappedRange::Open(std::wstring const& file, uint64_t end)
    {
      Close();
      FileBytes = 0;
      Error = 0;
      PageError = false;
      HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (h == INVALID_HANDLE_VALUE)
      {
        Error = GetLastError();
        return OpenFailed;
      }
      LARGE_INTEGER size;
      if (!GetFileSizeEx(h, &size))
      {
        Error = GetLastError();
        CloseHandle(h);
        return SizeFailed;
      }
      FileBytes = (uint64_t)size.QuadPart;
      if (FileBytes < end)
      {
        CloseHandle(h);
        return Short;
      }
      if (end > 0)
      {
        // exactly [0, end): a read-only mapping can't be larger than its file (ERROR_NOT_ENOUGH_MEMORY)
        HANDLE m = CreateFileMappingW(h, nullptr, PAGE_READONLY, (DWORD)(end >> 32), (DWORD)end, nullptr);
        if (!m)
        {
          Error = GetLastError();
          if (GetFileSizeEx(h, &size) && (uint64_t)size.QuadPart < end)
          {
            // shortened since its size was read: the size check's failure
            FileBytes = (uint64_t)size.QuadPart;
            CloseHandle(h);
            return Short;
          }
          CloseHandle(h);
          return MapFailed;
        }
        m_Mapping = m;
      }
      CloseHandle(h);   // the mapping keeps what it needs of the file: no handle, so no share access, while it's read
      m_End = end;
      return Ok;
    }

    bool MappedRange::Copy(uint64_t at, uint8_t* dst, size_t n)
    {
      Error = 0;
      PageError = false;
      if (at > m_End || n > m_End - at || (n && !m_Mapping))
      {
        Error = ERROR_HANDLE_EOF;
        return false;
      }
      ReadCounts& c = Counts();
      bool first = true;
      while (n)
      {
        if (!m_View || at < m_ViewAt || at >= m_ViewAt + m_ViewBytes)
        {
          if (m_View)
          {
            UnmapViewOfFile(m_View);
            m_View = nullptr;
            --c.Mapped;
          }
          const uint64_t start = at - at % Granularity();
          const size_t bytes = (size_t)std::min<uint64_t>(m_Window, m_End - start);
          void* v = MapViewOfFile((HANDLE)m_Mapping, FILE_MAP_READ, (DWORD)(start >> 32), (DWORD)start, bytes);
          if (!v)
          {
            Error = GetLastError();
            return false;
          }
          m_View = (uint8_t const*)v;
          m_ViewAt = start;
          m_ViewBytes = bytes;
          ++c.Views;
          c.MostMapped = std::max(c.MostMapped, ++c.Mapped);
        }
        const size_t take = (size_t)std::min<uint64_t>(n, m_ViewAt + m_ViewBytes - at);
        DWORD status = 0;
        if (!CopyFromView(dst, m_View + (at - m_ViewAt), take, &status))
        {
          Error = Win32Of(status);
          PageError = true;
          return false;
        }
        if (first && take < n)
          ++c.SplitCopies;
        first = false;
        c.Bytes += take;
        at += take;
        dst += take;
        n -= take;
      }
      return true;
    }

    void MappedRange::Close()
    {
      if (m_View)
      {
        UnmapViewOfFile(m_View);
        m_View = nullptr;
        --Counts().Mapped;
      }
      if (m_Mapping)
      {
        CloseHandle((HANDLE)m_Mapping);
        m_Mapping = nullptr;
      }
      m_End = 0;
      m_ViewAt = 0;
      m_ViewBytes = 0;
    }
  }

  // ---------------------------------------------------------------- the rebuild

  namespace
  {
    struct Bytes
    {
      std::unique_ptr<uint8_t[]> P;
      size_t Cap = 0, N = 0;
      void Room(size_t n)   // at least n bytes; the contents are not kept
      {
        if (n == 0)
          n = 1;
        if (n > Cap)
        {
          size_t c = std::max(n, (size_t)65536);
          P.reset(new uint8_t[c]);
          Cap = c;
        }
      }
    };

    // One entry being read: [Pos, End) of its file still to read, the window [Lo, Hi) of Buf already read.
    struct Stream
    {
      detail::MappedRange* File = nullptr;
      std::wstring const* Name = nullptr;
      uint64_t Pos = 0, End = 0;
      uint8_t* Buf = nullptr;
      size_t Cap = 0, Lo = 0, Hi = 0;
      uint64_t Left() const { return (uint64_t)(Hi - Lo) + (End - Pos); }
      size_t Have() const { return Hi - Lo; }
      uint8_t const* Ptr() const { return Buf + Lo; }
    };

    class Rebuilder
    {
    public:
      bool Run(Catalog const& c, Sha1 const& sha, uint64_t originalSize, Sink const& sink, Fail& fail, std::string& why);

    private:
      Catalog const* m_Cat = nullptr;
      Sink const* m_Sink = nullptr;
      Fail m_Fail = Fail::None;
      std::string m_Why;
      uint64_t m_Out = 0;
      std::unique_ptr<uint8_t[]> m_Read;
      Bytes m_A, m_B, m_Piece;
      std::unique_ptr<detail::Inflater> m_Inflate;

      bool Bad(Fail f, std::string const& w)
      {
        if (m_Fail == Fail::None)
        {
          m_Fail = f;
          m_Why = w;
        }
        return false;
      }
      std::string Show(Stream const& s) const { return m_Cat->Show(*s.Name); }
      bool Open(Place const& at, detail::MappedRange& h);
      bool Fill(Stream& s, size_t n, char const* ends);
      bool Skip(Stream& s, uint64_t n, char const* ends);
      bool Block(Stream& s, Bytes& out);
      bool SkipBlock(Stream& s);
      bool Emit(uint8_t const* p, size_t n);
      bool Whole(Stream& s);
      bool Patch(Stream& b, Stream& d);
    };

    // its cas file mapped over [0, the entry's end), its handle closed at once (detail::MappedRange); the failures as
    // the open and size check of a ReadFile reading gave them
    bool Rebuilder::Open(Place const& at, detail::MappedRange& h)
    {
      const uint64_t end = at.Offset + at.Size;
      const detail::MappedRange::Result r = h.Open(at.File, end);
      if (r == detail::MappedRange::Ok)
        return true;
      const DWORD e = h.Error;
      std::string name = m_Cat->Show(at.File);
      switch (r)
      {
      case detail::MappedRange::OpenFailed:
        if (e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION)
          return Bad(Fail::Sharing, sb::Fmt("Windows refused to share its file %s (another program has it open)", name.c_str()));
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND)
          return Bad(Fail::Missing, sb::Fmt("its file %s isn't there", name.c_str()));
        return Bad(Fail::Io, sb::Fmt("its file %s couldn't be opened (error %lu)", name.c_str(), e));
      case detail::MappedRange::Short:
        return Bad(Fail::Io, sb::Fmt("its file %s is %llu bytes, shorter than its catalog says (an entry up to %llu)",
          name.c_str(), (unsigned long long)h.FileBytes, (unsigned long long)end));
      case detail::MappedRange::SizeFailed:
      case detail::MappedRange::MapFailed:
      default:
        return Bad(Fail::Io, sb::Fmt("its file %s couldn't be read (error %lu)", name.c_str(), e));
      }
    }

    // at least n bytes in the window
    bool Rebuilder::Fill(Stream& s, size_t n, char const* ends)
    {
      if (s.Have() >= n)
        return true;
      if (s.Left() < n)
        return Bad(Fail::Sizes, ends);
      if (n > s.Cap)
        return Bad(Fail::Sizes, sb::Fmt("a block of %zu bytes is larger than the tools' read buffer", n));
      if (s.Lo)
      {
        memmove(s.Buf, s.Buf + s.Lo, s.Have());
        s.Hi -= s.Lo;
        s.Lo = 0;
      }
      // (n <= Cap and Have() < n: room > 0; Left() >= n: left > 0)
      const uint64_t room = s.Cap - s.Hi, left = s.End - s.Pos;
      const size_t want = (size_t)std::min(room, left);
      if (!s.File->Copy(s.Pos, s.Buf + s.Hi, want))
      {
        // a view that couldn't be mapped, or a page that couldn't be read in: as a ReadFile error was
        const DWORD e = s.File->Error;
        if (e == ERROR_LOCK_VIOLATION || e == ERROR_SHARING_VIOLATION)
          return Bad(Fail::Sharing, sb::Fmt("Windows refused to share its file %s (another program has it open)", Show(s).c_str()));
        if (e == ERROR_HANDLE_EOF)
          return Bad(Fail::Io, sb::Fmt("its file %s ends before its catalog says (at 0x%llX)", Show(s).c_str(), (unsigned long long)s.Pos));
        return Bad(Fail::Io, sb::Fmt("its file %s couldn't be read (error %lu)", Show(s).c_str(), e));
      }
      s.Pos += want;
      s.Hi += want;
      return true;
    }

    bool Rebuilder::Skip(Stream& s, uint64_t n, char const* ends)
    {
      if (s.Left() < n)
        return Bad(Fail::Sizes, ends);
      if (n <= s.Have())
      {
        s.Lo += (size_t)n;
        return true;
      }
      n -= s.Have();
      s.Lo = s.Hi = 0;
      s.Pos += n;
      return true;
    }

    // one block {u32 BE decompressed size, u16 BE kind, u16 BE stored size}, decoded into out
    bool Rebuilder::Block(Stream& s, Bytes& out)
    {
      if (!Fill(s, 8, "its data ends inside a block's header"))
        return false;
      uint8_t const* h = s.Ptr();
      uint32_t size = Be32(h);
      uint16_t kind = Be16(h + 4), stored = Be16(h + 6);
      unsigned k = (unsigned)kind >> 8;
      if (k != 0x09 && k != 0x02 && k != 0x00)
        return Bad(Fail::BlockKind, sb::Fmt("a block kind the tools don't read (0x%04X)", (unsigned)kind));
      if (size > detail::MaxBlockBytes)
        return Bad(Fail::Sizes, sb::Fmt("a block says it holds %u bytes, more than the %u the tools take", size, detail::MaxBlockBytes));
      out.Room(size);
      out.N = size;
      if (k == 0x00)
      {
        // stored: the decompressed size is its length (its 16-bit stored-size field is not)
        s.Lo += 8;
        if (s.Left() < size)
          return Bad(Fail::Sizes, "its data ends inside a block");
        size_t done = 0;
        while (done < size)
        {
          if (s.Have() == 0 && !Fill(s, 1, "its data ends inside a block"))
            return false;
          size_t take = std::min(s.Have(), (size_t)size - done);
          memcpy(out.P.get() + done, s.Ptr(), take);
          s.Lo += take;
          done += take;
        }
        return true;
      }
      if (!Fill(s, 8 + (size_t)stored, "its data ends inside a block"))
        return false;
      uint8_t const* src = s.Ptr() + 8;
      if (k == 0x09)
      {
        size_t at = 0;
        detail::Lz4Error e = detail::Lz4Block(src, stored, out.P.get(), size, at);
        if (e != detail::Lz4Ok)
          return Bad(Fail::Sizes, sb::Fmt("an LZ4 block couldn't be read (%s, at byte %zu of %u)", detail::Lz4Text(e), at, (unsigned)stored));
      }
      else
      {
        if (!m_Inflate)
          m_Inflate.reset(new detail::Inflater);
        ptrdiff_t got = m_Inflate->Run(src, stored, out.P.get(), size);
        if (got < 0)
          return Bad(Fail::Sizes, sb::Fmt("a zlib block couldn't be read (ufbx_inflate error %d)", (int)got));
        if ((uint64_t)got != size)
          return Bad(Fail::Sizes, sb::Fmt("a zlib block came out %llu bytes, not its %u", (unsigned long long)got, size));
      }
      s.Lo += 8 + (size_t)stored;
      return true;
    }

    bool Rebuilder::SkipBlock(Stream& s)
    {
      if (!Fill(s, 8, "its data ends inside a block's header"))
        return false;
      uint8_t const* h = s.Ptr();
      uint32_t size = Be32(h);
      uint16_t kind = Be16(h + 4), stored = Be16(h + 6);
      unsigned k = (unsigned)kind >> 8;
      if (k != 0x09 && k != 0x02 && k != 0x00)
        return Bad(Fail::BlockKind, sb::Fmt("a block kind the tools don't read (0x%04X)", (unsigned)kind));
      return Skip(s, 8ull + (k == 0x00 ? (uint64_t)size : (uint64_t)stored), "its data ends inside a block");
    }

    bool Rebuilder::Emit(uint8_t const* p, size_t n)
    {
      if (n == 0)
        return true;
      m_Out += n;
      if (!(*m_Sink)(p, n))
        return Bad(Fail::Cancelled, "its reader stopped");
      return true;
    }

    bool Rebuilder::Whole(Stream& s)
    {
      while (s.Left() > 0)
        if (!Block(s, m_A) || !Emit(m_A.P.get(), m_A.N))
          return false;
      return true;
    }

    // The delta's instructions and its blocks share one cursor. Each instruction: u32 BE, type = top 4 bits,
    // count = low 28 bits.
    bool Rebuilder::Patch(Stream& b, Stream& d)
    {
      static char const* const InsEnds = "its patch ends inside an instruction";
      static char const* const NoBase = "its patch uses more base blocks than its base has";
      while (d.Left() > 0)
      {
        if (!Fill(d, 4, InsEnds))
          return false;
        uint32_t packed = Be32(d.Ptr());
        d.Lo += 4;
        uint32_t type = packed >> 28, count = packed & 0x0FFFFFFFu;
        switch (type)
        {
        case 0:   // copy count base blocks
          for (uint32_t i = 0; i < count; ++i)
          {
            if (b.Left() == 0)
              return Bad(Fail::Sizes, NoBase);
            if (!Block(b, m_A) || !Emit(m_A.P.get(), m_A.N))
              return false;
          }
          break;
        case 1:   // one base block B; count x {u16 copyTo, u16 skip}: B[at:copyTo], the next delta block, at = copyTo + skip; then B[at:]
        {
          if (b.Left() == 0)
            return Bad(Fail::Sizes, NoBase);
          if (!Block(b, m_A))
            return false;
          size_t at = 0;
          for (uint32_t i = 0; i < count; ++i)
          {
            if (!Fill(d, 4, InsEnds))
              return false;
            size_t copyTo = Be16(d.Ptr()), skip = Be16(d.Ptr() + 2);
            d.Lo += 4;
            if (copyTo < at || copyTo > m_A.N)
              return Bad(Fail::Sizes, sb::Fmt("its patch points outside its base block (to %zu, from %zu, of %zu)", copyTo, at, m_A.N));
            if (!Emit(m_A.P.get() + at, copyTo - at))
              return false;
            if (!Block(d, m_B) || !Emit(m_B.P.get(), m_B.N))
              return false;
            at = copyTo + skip;
          }
          if (at > m_A.N)
            return Bad(Fail::Sizes, sb::Fmt("its patch skips past its base block (to %zu, of %zu)", at, m_A.N));
          if (!Emit(m_A.P.get() + at, m_A.N - at))
            return false;
          break;
        }
        case 2:   // one base block B; u16 newSize - 1; count bytes of fixes {u16 at, u8 skip, u8 add, add bytes}
        {
          if (b.Left() == 0)
            return Bad(Fail::Sizes, NoBase);
          if (!Block(b, m_A))
            return false;
          if (!Fill(d, 2, InsEnds))
            return false;
          size_t newSize = (size_t)Be16(d.Ptr()) + 1;
          d.Lo += 2;
          m_Piece.Room(newSize);
          m_Piece.N = 0;
          auto add = [&](uint8_t const* p, size_t n) -> bool
          {
            if (n > newSize - m_Piece.N)
              return Bad(Fail::Sizes, sb::Fmt("a patched block came out over its %zu bytes", newSize));
            if (n)
              memcpy(m_Piece.P.get() + m_Piece.N, p, n);
            m_Piece.N += n;
            return true;
          };
          uint64_t left = count;
          size_t at = 0;
          while (left > 0)
          {
            if (left < 4)
              return Bad(Fail::Sizes, sb::Fmt("a patch's fixes run past their %u bytes", count));
            if (!Fill(d, 4, InsEnds))
              return false;
            size_t to = Be16(d.Ptr()), skip = d.Ptr()[2], added = d.Ptr()[3];
            d.Lo += 4;
            left -= 4;
            if (to < at || to > m_A.N)
              return Bad(Fail::Sizes, sb::Fmt("its patch points outside its base block (to %zu, from %zu, of %zu)", to, at, m_A.N));
            if (!add(m_A.P.get() + at, to - at))
              return false;
            if (added > left)
              return Bad(Fail::Sizes, sb::Fmt("a patch's fixes run past their %u bytes", count));
            if (!Fill(d, added, InsEnds))
              return false;
            if (!add(d.Ptr(), added))
              return false;
            d.Lo += added;
            left -= added;
            at = to + skip;
          }
          if (at > m_A.N)
            return Bad(Fail::Sizes, sb::Fmt("its patch skips past its base block (to %zu, of %zu)", at, m_A.N));
          if (!add(m_A.P.get() + at, m_A.N - at))
            return false;
          if (m_Piece.N != newSize)
            return Bad(Fail::Sizes, sb::Fmt("a patched block came out %zu bytes, not %zu", m_Piece.N, newSize));
          if (!Emit(m_Piece.P.get(), m_Piece.N))
            return false;
          break;
        }
        case 3:   // copy count delta blocks
          for (uint32_t i = 0; i < count; ++i)
            if (!Block(d, m_B) || !Emit(m_B.P.get(), m_B.N))
              return false;
          break;
        case 4:   // skip count base blocks
          for (uint32_t i = 0; i < count; ++i)
          {
            if (b.Left() == 0)
              return Bad(Fail::Sizes, NoBase);
            if (!SkipBlock(b))
              return false;
          }
          break;
        default:
          return Bad(Fail::BlockKind, sb::Fmt("a patch instruction the tools don't read (%u)", type));
        }
      }
      // after the last instruction: the rest of the base
      return Whole(b);
    }

    bool Rebuilder::Run(Catalog const& c, Sha1 const& sha, uint64_t originalSize, Sink const& sink, Fail& fail, std::string& why)
    {
      m_Cat = &c;
      m_Sink = &sink;
      m_Fail = Fail::None;
      m_Why.clear();
      m_Out = 0;
      bool ok = false;
      try
      {
        if (!m_Read)
          m_Read.reset(new uint8_t[ReadBufferBytes]);
        Place full;
        Sha1 baseSha, deltaSha;
        if (c.Full(sha, full))
        {
          detail::MappedRange h;   // (its view and mapping released when the bank is done)
          if (Open(full, h))
          {
            Stream s;
            s.File = &h;
            s.Name = &full.File;
            s.Pos = full.Offset;
            s.End = full.Offset + full.Size;
            s.Buf = m_Read.get();
            s.Cap = ReadBufferBytes;
            ok = Whole(s);
          }
        }
        else if (c.Delta(sha, baseSha, deltaSha))
        {
          Place base, delta;
          if (!c.Full(baseSha, base))
            Bad(Fail::Missing, sb::Fmt("its patch's base (%s) isn't in the game's catalogs", baseSha.Hex().c_str()));
          else if (!c.Full(deltaSha, delta))
            Bad(Fail::Missing, sb::Fmt("its patch (%s) isn't in the game's catalogs", deltaSha.Hex().c_str()));
          else
          {
            detail::MappedRange hb, hd;
            if (Open(base, hb) && Open(delta, hd))
            {
              Stream b, d;
              b.File = &hb;
              b.Name = &base.File;
              b.Pos = base.Offset;
              b.End = base.Offset + base.Size;
              b.Buf = m_Read.get();
              b.Cap = ReadBufferBytes / 2;
              d.File = &hd;
              d.Name = &delta.File;
              d.Pos = delta.Offset;
              d.End = delta.Offset + delta.Size;
              d.Buf = m_Read.get() + ReadBufferBytes / 2;
              d.Cap = ReadBufferBytes / 2;
              ok = Patch(b, d);
            }
          }
        }
        else
          Bad(Fail::Missing, sb::Fmt("its data (%s) isn't in the game's catalogs", sha.Hex().c_str()));
        if (ok && m_Out != originalSize)
          ok = Bad(Fail::Sizes, sb::Fmt("rebuilt to %llu bytes, not the %llu its superbundle says",
            (unsigned long long)m_Out, (unsigned long long)originalSize));
      }
      catch (std::bad_alloc const&)
      {
        ok = false;
        m_Fail = Fail::Memory;
        m_Why = "out of memory";
      }
      fail = ok ? Fail::None : m_Fail;
      why = ok ? std::string() : m_Why;
      m_Sink = nullptr;
      return ok;
    }
  }

  bool Rebuild(Catalog const& c, Sha1 const& sha, uint64_t originalSize, Sink const& sink, Fail& fail, std::string& why)
  {
    static Rebuilder s_Rebuilder;   // one thread: its read buffer and block buffers are reused between banks
    return s_Rebuilder.Run(c, sha, originalSize, sink, fail, why);
  }
}
