// GameAnimsHelper: data root, superbundles and their animation banks; the DbObject pull parser. See Sb.h.
#include "Sb.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <map>
#include <set>

namespace sb
{
  // ---------------------------------------------------------------- utilities

  std::string Utf8(std::wstring const& w)
  {
    if (w.empty())
      return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0)
      return std::string();
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
  }

  std::wstring Wide(std::string const& s)
  {
    if (s.empty())
      return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0)
      return std::wstring();
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
  }

  std::string Fmt(char const* fmt, ...)
  {
    char buf[1024];
    va_list a;
    va_start(a, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, a);
    va_end(a);
    if (n < 0)
      return std::string();
    if ((size_t)n < sizeof buf)
      return std::string(buf, (size_t)n);
    std::string s((size_t)n + 1, '\0');
    va_start(a, fmt);
    vsnprintf(&s[0], s.size(), fmt, a);
    va_end(a);
    s.resize((size_t)n);
    return s;
  }

  std::wstring Join(std::wstring const& a, std::wstring const& b)
  {
    if (a.empty())
      return b;
    if (a.back() == L'\\' || a.back() == L'/')
      return a + b;
    return a + L"\\" + b;
  }

  std::wstring FullPath(std::wstring const& p)
  {
    if (p.empty())
      return p;
    DWORD n = GetFullPathNameW(p.c_str(), 0, nullptr, nullptr);
    if (n == 0)
      return p;
    std::wstring out((size_t)n, L'\0');
    DWORD m = GetFullPathNameW(p.c_str(), n, &out[0], nullptr);
    if (m == 0 || m >= n)
      return p;
    out.resize(m);
    while (out.size() > 3 && (out.back() == L'\\' || out.back() == L'/'))
      out.pop_back();
    return out;
  }

  bool IsAbsolute(std::wstring const& p)
  {
    if (p.empty())
      return false;
    if (p[0] == L'\\' || p[0] == L'/')
      return true;
    return p.size() >= 2 && p[1] == L':';
  }

  bool IsDir(std::wstring const& p)
  {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
  }

  bool IsFile(std::wstring const& p)
  {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
  }

  bool SameNoCase(std::wstring const& a, std::wstring const& b)
  {
    return CompareStringOrdinal(a.c_str(), (int)a.size(), b.c_str(), (int)b.size(), TRUE) == CSTR_EQUAL;
  }

  static bool LessNoCase(std::wstring const& a, std::wstring const& b)
  {
    int c = CompareStringOrdinal(a.c_str(), (int)a.size(), b.c_str(), (int)b.size(), TRUE);
    if (c != CSTR_EQUAL)
      return c == CSTR_LESS_THAN;
    return a < b;
  }

  std::vector<std::wstring> ListDir(std::wstring const& dir, bool folders)
  {
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(Join(dir, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE)
      return out;
    do
    {
      if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
        continue;
      bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
      if (isDir == folders)
        out.push_back(fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end(), LessNoCase);
    return out;
  }

  std::string Relative(std::wstring const& path, std::wstring const& root)
  {
    if (!root.empty() && path.size() > root.size() + 1 &&
        CompareStringOrdinal(path.c_str(), (int)root.size(), root.c_str(), (int)root.size(), TRUE) == CSTR_EQUAL)
    {
      size_t at = root.size();
      if (root.back() == L'\\' || root.back() == L'/')
        return Utf8(path.substr(at));
      if (path[at] == L'\\' || path[at] == L'/')
        return Utf8(path.substr(at + 1));
    }
    return Utf8(path);
  }

  std::string ShowPath(std::wstring const& path, std::wstring const& game)
  {
    if (!game.empty())
    {
      std::wstring p = FullPath(path), g = FullPath(game);
      while (g.size() > 3 && (g.back() == L'\\' || g.back() == L'/'))
        g.pop_back();
      if (SameNoCase(p, g))
        return "the game folder";
      return Relative(p, g);
    }
    return Utf8(path);
  }

  // ---------------------------------------------------------------- MappedFile

  bool MappedFile::Open(std::wstring const& path, std::string& why, bool* sharing)
  {
    Close();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
      DWORD e = GetLastError();
      if (e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION)
      {
        if (sharing)
          *sharing = true;
        why = "couldn't be opened: Windows refused to share it (another program has it open)";
      }
      else
        why = Fmt("couldn't be opened (error %lu)", e);
      return false;
    }
    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size))
    {
      DWORD e = GetLastError();
      CloseHandle(h);
      why = Fmt("couldn't be read (error %lu)", e);
      return false;
    }
    if (size.QuadPart == 0)
    {
      CloseHandle(h);
      return true;
    }
    if (size.QuadPart > (1ll << 31))
    {
      CloseHandle(h);
      why = Fmt("is %lld bytes, more than the tools read (2 GB)", (long long)size.QuadPart);
      return false;
    }
    HANDLE m = CreateFileMappingW(h, nullptr, PAGE_READONLY, 0, 0, nullptr);
    DWORD e = GetLastError();
    CloseHandle(h);
    if (!m)
    {
      why = Fmt("couldn't be mapped (error %lu)", e);
      return false;
    }
    void* v = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
    e = GetLastError();
    CloseHandle(m);   // the view keeps the mapping
    if (!v)
    {
      why = Fmt("couldn't be mapped (error %lu)", e);
      return false;
    }
    m_View = (uint8_t const*)v;
    m_Size = (size_t)size.QuadPart;
    return true;
  }

  void MappedFile::Close()
  {
    if (m_View)
      UnmapViewOfFile(m_View);
    m_View = nullptr;
    m_Size = 0;
  }

  // ---------------------------------------------------------------- DbObject

  bool DbEntry::Is(char const* name) const
  {
    size_t n = strlen(name);
    return Name && NameLen == n && memcmp(Name, name, n) == 0;
  }

  bool DbEntry::Int(int64_t& v) const
  {
    if (Kind == DbI32 && Size == 4)
    {
      int32_t x;
      memcpy(&x, Value, 4);
      v = x;
      return true;
    }
    if (Kind == DbI64 && Size == 8)
    {
      memcpy(&v, Value, 8);
      return true;
    }
    return false;
  }

  bool DbEntry::Bool(bool& v) const
  {
    if (Kind != DbBool || Size != 1)
      return false;
    v = Value[0] != 0;
    return true;
  }

  std::string DbEntry::Str() const
  {
    if (Kind != DbString || !Value)
      return std::string();
    return std::string((char const*)Value, Size);
  }

  // 0: read; 1: runs past the end; 2: more than 64 bits
  static int Leb(uint8_t const* d, size_t& p, size_t end, uint64_t& v)
  {
    uint64_t r = 0;
    unsigned shift = 0;
    for (;;)
    {
      if (p >= end)
        return 1;
      uint8_t b = d[p++];
      if (shift > 63 || (shift == 63 && (b & 0x7E) != 0))
        return 2;
      r |= (uint64_t)(b & 0x7F) << shift;
      if (!(b & 0x80))
        break;
      shift += 7;
    }
    v = r;
    return 0;
  }

  DbStep DbCursor::Next(DbEntry& e, std::string& detail)
  {
    if (!m_D || m_P >= m_End)
      return DbStep::End;
    size_t at = m_P;
    uint8_t t = m_D[at];
    if (t == 0)
    {
      m_P = m_End;
      return DbStep::End;
    }
    size_t p = at + 1;
    DbEntry x;
    x.Type = t;
    x.Kind = (uint8_t)(t & 0x1F);
    x.At = at;
    if (!(t & 0x80))
    {
      void const* z = p < m_End ? memchr(m_D + p, 0, m_End - p) : nullptr;
      if (!z)
      {
        detail = Fmt("a name runs past its end at 0x%zX", at);
        m_P = m_End;
        return DbStep::Failed;
      }
      x.Name = (char const*)(m_D + p);
      x.NameLen = (size_t)((uint8_t const*)z - (m_D + p));
      p += x.NameLen + 1;
    }
    size_t fixed = 0;
    switch (x.Kind)
    {
    case DbList:
    case DbObject:
    case DbString:
    case DbBlob:
    {
      uint64_t n = 0;
      size_t lp = p;
      int r = Leb(m_D, p, m_End, n);
      if (r != 0)
      {
        detail = r == 1 ? Fmt("a size runs past its end at 0x%zX", lp) : Fmt("a size of more than 64 bits at 0x%zX", lp);
        m_P = m_End;
        return DbStep::Failed;
      }
      if (n > (uint64_t)(m_End - p))
      {
        detail = Fmt("an entry runs past its end at 0x%zX", at);
        m_P = m_End;
        return DbStep::Failed;
      }
      x.Value = m_D + p;
      x.Size = (size_t)n;
      p += (size_t)n;
      if (x.Kind == DbString && x.Size > 0)
        x.Size -= 1;   // the size counts the terminating 0
      break;
    }
    case DbBool: fixed = 1; break;
    case DbI32: fixed = 4; break;
    case DbF32: fixed = 4; break;
    case DbI64: fixed = 8; break;
    case DbF64: fixed = 8; break;
    case DbGuid: fixed = 16; break;
    case DbSha1: fixed = 20; break;
    default:
      detail = Fmt("an unknown entry kind 0x%02X at 0x%zX", (unsigned)x.Kind, at);
      m_P = m_End;
      return DbStep::Failed;
    }
    if (fixed)
    {
      if (fixed > m_End - p)
      {
        detail = Fmt("an entry runs past its end at 0x%zX", at);
        m_P = m_End;
        return DbStep::Failed;
      }
      x.Value = m_D + p;
      x.Size = fixed;
      p += fixed;
    }
    m_P = p;
    e = x;
    return DbStep::Entry;
  }

  DbCursor DbCursor::Enter(DbEntry const& list) const
  {
    if (!list.Value || (list.Kind != DbList && list.Kind != DbObject))
      return DbCursor();
    size_t b = (size_t)(list.Value - m_D);
    return DbCursor(m_D, m_N, b, b + list.Size);
  }

  bool DbRoot(uint8_t const* file, size_t bytes, DbEntry& root, std::string& detail)
  {
    size_t o = 0;
    if (bytes >= 4 && file[0] == 0x00 && file[1] == 0xD1 && file[2] == 0xCE && file[3] == 0x01)
      o = DbHeaderBytes;
    if (!file || o >= bytes)
    {
      detail = Fmt("it ends before its object at 0x%zX", o);
      return false;
    }
    DbCursor c(file, bytes, o, bytes);
    DbStep s = c.Next(root, detail);
    if (s == DbStep::Failed)
      return false;
    if (s == DbStep::End)
    {
      detail = Fmt("no entry at 0x%zX", o);
      return false;
    }
    return true;
  }

  // ---------------------------------------------------------------- roots

  // parent\<name>, the folder's own spelling, matched case-insensitively; "" if none
  static std::wstring Child(std::wstring const& parent, wchar_t const* name)
  {
    if (parent.empty())
      return std::wstring();
    for (auto const& d : ListDir(parent, true))
      if (SameNoCase(d, name))
        return Join(parent, d);
    return std::wstring();
  }

  static bool HasCatalog(std::wstring const& side)
  {
    if (side.empty())
      return false;
    std::wstring gc = Child(side, L"gameconfigurations");
    if (gc.empty())
      return false;
    for (auto const& pkg : ListDir(gc, true))
      if (IsFile(Join(Join(gc, pkg), L"cas.cat")))
        return true;
    return false;
  }

  bool FindRoots(std::wstring const& game, std::wstring const& data, Roots& out, std::string& why)
  {
    out = Roots();
    if (game.empty())
    {
      why = "no game folder was given";
      return false;
    }
    out.Game = FullPath(game);
    if (data.empty())
      out.Root = out.Game;
    else if (IsAbsolute(data))
      out.Root = FullPath(data);
    else
      out.Root = FullPath(Join(out.Game, data));
    if (!IsDir(out.Root))
    {
      std::string shown = ShowPath(out.Root, out.Game);
      why = shown == "the game folder" ? std::string("the game folder isn't there") : Fmt("%s isn't a folder", shown.c_str());
      return false;
    }
    std::wstring d = Child(out.Root, L"data"), p = Child(out.Root, L"patch");
    out.DataSide = Child(d, L"win32");
    out.PatchSide = Child(p, L"win32");
    if (!HasCatalog(out.DataSide) && !HasCatalog(out.PatchSide))
    {
      why = Fmt("no Win32\\gameconfigurations\\*\\cas.cat under Data or Patch in %s", ShowPath(out.Root, out.Game).c_str());
      return false;
    }
    return true;
  }

  // ---------------------------------------------------------------- superbundles

  static std::wstring FinalPath(std::wstring const& dir)
  {
    HANDLE h = CreateFileW(dir.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE)
      return std::wstring();
    wchar_t buf[1024];
    DWORD n = GetFinalPathNameByHandleW(h, buf, 1024, FILE_NAME_NORMALIZED);
    CloseHandle(h);
    if (n == 0 || n >= 1024)
      return std::wstring();
    std::wstring s(buf, n);
    for (auto& c : s)
      c = (wchar_t)towlower(c);
    return s;
  }

  static bool EndsNoCase(std::wstring const& s, wchar_t const* tail)
  {
    size_t n = wcslen(tail);
    if (s.size() < n)
      return false;
    return CompareStringOrdinal(s.c_str() + s.size() - n, (int)n, tail, (int)n, TRUE) == CSTR_EQUAL;
  }

  // the *.toc files under base\rel through real folders only (each real folder's final path goes into seen); the
  // directory links met are put in links (path under base, depth) for WalkTocs
  static void WalkReal(std::wstring const& base, std::wstring const& rel, int depth, std::set<std::wstring>& seen,
    std::vector<std::wstring>& out, std::vector<std::pair<std::wstring, int>>& links)
  {
    std::wstring dir = rel.empty() ? base : Join(base, rel);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(Join(dir, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE)
      return;
    std::vector<std::wstring> dirs;
    do
    {
      if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
        continue;
      std::wstring r = rel.empty() ? std::wstring(fd.cFileName) : Join(rel, fd.cFileName);
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
      {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
          links.push_back(std::make_pair(r, depth + 1));
        else
          dirs.push_back(r);
      }
      else if (EndsNoCase(r, L".toc"))
        out.push_back(r);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (depth < 32)
      for (auto const& d : dirs)
      {
        std::wstring f = FinalPath(Join(base, d));
        if (!f.empty() && !seen.insert(f).second)
          continue;
        WalkReal(base, d, depth + 1, seen, out, links);
      }
  }

  // every *.toc under base (rel: its path under base). The real folders are walked first; then each directory link,
  // only when its final path wasn't walked already. So a folder reached both directly and through a link is read once,
  // under its own path, and link loops end.
  static void WalkTocs(std::wstring const& base, std::wstring const& rel, int depth, std::set<std::wstring>& seen,
    std::vector<std::wstring>& out)
  {
    std::vector<std::pair<std::wstring, int>> links;
    WalkReal(base, rel, depth, seen, out, links);
    for (size_t i = 0; i < links.size(); ++i)   // links met inside followed links are added to the end
    {
      std::pair<std::wstring, int> l = links[i];
      if (l.second > 32)
        continue;
      std::wstring f = FinalPath(Join(base, l.first));
      if (f.empty() || !seen.insert(f).second)
        continue;
      WalkReal(base, l.first, l.second, seen, out, links);
    }
  }

  static std::string LowerAscii(std::string s)
  {
    for (auto& c : s)
      if (c >= 'A' && c <= 'Z')
        c = (char)(c - 'A' + 'a');
    return s;
  }

  namespace
  {
    struct SbFile { std::wstring Toc; std::string Name, Key; bool Patch; };

    struct ResFields
    {
      DbEntry Name, Sha, Size, Original, Type;
      bool HasName = false, HasSha = false, HasSize = false, HasOriginal = false, HasType = false;
    };
  }

  static bool ReadSb(Roots const& r, SbFile const& f, std::wstring const& sbPath, MappedFile const& m, std::vector<AntRes>& out,
    std::set<std::string>& names, std::vector<std::string>& skipped, std::string& why)
  {
    std::string file = Relative(sbPath, r.Root), detail;
    auto bad = [&](std::string const& d) { why = Fmt("its file %s couldn't be read (%s)", file.c_str(), d.c_str()); return false; };
    DbEntry root;
    if (!DbRoot(m.Data(), m.Size(), root, detail))
      return bad(detail);
    if (root.Kind != DbObject)
      return bad(Fmt("its first entry, at 0x%zX, isn't an object", root.At));
    DbCursor top = DbCursor(m.Data(), m.Size(), 0, m.Size()).Enter(root);
    DbEntry e;
    DbStep s;
    while ((s = top.Next(e, detail)) == DbStep::Entry)
    {
      if (!e.Is("bundles"))
        continue;
      if (e.Kind != DbList)
        return bad(Fmt("its bundles, at 0x%zX, aren't a list", e.At));
      DbCursor bundles = top.Enter(e);
      DbEntry b;
      DbStep bs;
      while ((bs = bundles.Next(b, detail)) == DbStep::Entry)
      {
        if (b.Kind != DbObject)
          return bad(Fmt("a bundle at 0x%zX isn't an object", b.At));
        // its path and its res list, in whatever order they come
        std::string bundlePath;
        DbEntry res;
        bool hasRes = false;
        DbCursor fields = bundles.Enter(b);
        DbEntry x;
        DbStep xs;
        while ((xs = fields.Next(x, detail)) == DbStep::Entry)
        {
          if (x.Is("path"))
          {
            if (x.Kind != DbString)
              return bad(Fmt("a bundle's path at 0x%zX isn't a string", x.At));
            bundlePath = x.Str();
          }
          else if (x.Is("res"))
          {
            if (x.Kind != DbList)
              return bad(Fmt("a bundle's res at 0x%zX aren't a list", x.At));
            res = x;
            hasRes = true;
          }
        }
        if (xs == DbStep::Failed)
          return bad(detail);
        if (!hasRes)
          continue;
        DbCursor list = fields.Enter(res);
        DbEntry one;
        DbStep os;
        while ((os = list.Next(one, detail)) == DbStep::Entry)
        {
          if (one.Kind != DbObject)
            return bad(Fmt("a res entry at 0x%zX isn't an object", one.At));
          ResFields rf;
          DbCursor rc = list.Enter(one);
          DbEntry y;
          DbStep ys;
          while ((ys = rc.Next(y, detail)) == DbStep::Entry)
          {
            if (y.Is("name")) { rf.Name = y; rf.HasName = true; }
            else if (y.Is("sha1")) { rf.Sha = y; rf.HasSha = true; }
            else if (y.Is("size")) { rf.Size = y; rf.HasSize = true; }
            else if (y.Is("originalSize")) { rf.Original = y; rf.HasOriginal = true; }
            else if (y.Is("resType")) { rf.Type = y; rf.HasType = true; }
          }
          if (ys == DbStep::Failed)
            return bad(detail);
          int64_t type = 0;
          if (!rf.HasType || !rf.Type.Int(type))
            continue;
          bool ant = rf.Type.Kind == DbI32 ? (uint32_t)type == AntStateResType : type == (int64_t)AntStateResType;
          if (!ant)
            continue;
          // an animation bank: its name, sha1 and original size are needed
          if (!rf.HasName || rf.Name.Kind != DbString)
            return bad(Fmt("an animation bank's entry at 0x%zX has no name", one.At));
          if (!rf.HasSha || rf.Sha.Kind != DbSha1)
            return bad(Fmt("an animation bank's entry at 0x%zX has no sha1", one.At));
          int64_t original = 0, size = 0;
          if (!rf.HasOriginal || !rf.Original.Int(original) || original < 0)
            return bad(Fmt("an animation bank's entry at 0x%zX has no originalSize", one.At));
          if (rf.HasSize && (!rf.Size.Int(size) || size < 0))
            return bad(Fmt("an animation bank's entry at 0x%zX has a size that isn't a count", one.At));
          AntRes a;
          a.Name = rf.Name.Str();
          memcpy(a.Sha.B, rf.Sha.Value, 20);
          a.Size = (uint64_t)size;
          a.OriginalSize = (uint64_t)original;
          a.Bundle = bundlePath;
          a.Superbundle = f.Name;
          a.Patch = f.Patch;
          if (!names.insert(a.Name).second)
          {
            skipped.push_back(Fmt("%s: listed again in %s (bundle %s, %s side); the first is kept", a.Name.c_str(),
              f.Name.c_str(), bundlePath.c_str(), f.Patch ? "Patch" : "Data"));
            continue;
          }
          out.push_back(a);
        }
        if (os == DbStep::Failed)
          return bad(detail);
      }
      if (bs == DbStep::Failed)
        return bad(detail);
    }
    if (s == DbStep::Failed)
      return bad(detail);
    return true;
  }

  bool ListAntRes(Roots const& r, std::vector<AntRes>& out, std::vector<std::wstring>& filesRead,
    std::vector<std::string>& skipped, std::string& why, bool* sharing)
  {
    out.clear();
    std::map<std::string, SbFile> sides[2];   // 0 Patch, 1 Data; by lower-case name
    for (int side = 0; side < 2; ++side)
    {
      std::wstring const& dir = side == 0 ? r.PatchSide : r.DataSide;
      if (dir.empty())
        continue;
      std::set<std::wstring> seen;
      std::wstring f = FinalPath(dir);
      if (!f.empty())
        seen.insert(f);
      std::vector<std::wstring> tocs;
      WalkTocs(dir, std::wstring(), 0, seen, tocs);
      for (auto const& rel : tocs)
      {
        SbFile s;
        s.Toc = Join(dir, rel);
        s.Name = Utf8(rel.substr(0, rel.size() - 4));
        std::replace(s.Name.begin(), s.Name.end(), '\\', '/');
        s.Key = LowerAscii(s.Name);
        s.Patch = side == 0;
        sides[side].insert(std::make_pair(s.Key, s));   // a second one of the same name on one side: the first stays
      }
    }
    std::vector<SbFile const*> order;
    for (auto const& kv : sides[0])
      order.push_back(&kv.second);
    for (auto const& kv : sides[1])
      if (!sides[0].count(kv.first))
        order.push_back(&kv.second);

    std::set<std::string> names;
    for (SbFile const* f : order)
    {
      std::string w, detail;
      MappedFile toc;
      std::string tocName = Relative(f->Toc, r.Root);
      if (!toc.Open(f->Toc, w, sharing))
      {
        why = Fmt("its file %s %s", tocName.c_str(), w.c_str());
        return false;
      }
      filesRead.push_back(f->Toc);
      DbEntry root;
      if (!DbRoot(toc.Data(), toc.Size(), root, detail))
      {
        why = Fmt("its file %s couldn't be read (%s)", tocName.c_str(), detail.c_str());
        return false;
      }
      if (root.Kind != DbObject)
      {
        why = Fmt("its file %s couldn't be read (its first entry, at 0x%zX, isn't an object)", tocName.c_str(), root.At);
        return false;
      }
      bool isCas = false;
      DbCursor c = DbCursor(toc.Data(), toc.Size(), 0, toc.Size()).Enter(root);
      DbEntry e;
      DbStep s;
      while ((s = c.Next(e, detail)) == DbStep::Entry)
        if (e.Is("cas"))
        {
          bool v = false;
          isCas = e.Bool(v) && v;
        }
      if (s == DbStep::Failed)
      {
        why = Fmt("its file %s couldn't be read (%s)", tocName.c_str(), detail.c_str());
        return false;
      }
      toc.Close();
      if (!isCas)
      {
        skipped.push_back(Fmt("superbundle %s (%s side) skipped: its toc doesn't say cas", f->Name.c_str(), f->Patch ? "Patch" : "Data"));
        continue;
      }
      std::wstring sbPath = f->Toc.substr(0, f->Toc.size() - 4) + L".sb";
      if (!IsFile(sbPath))
      {
        skipped.push_back(Fmt("superbundle %s (%s side) skipped: its sb isn't there", f->Name.c_str(), f->Patch ? "Patch" : "Data"));
        continue;
      }
      MappedFile sbm;
      if (!sbm.Open(sbPath, w, sharing))
      {
        why = Fmt("its file %s %s", Relative(sbPath, r.Root).c_str(), w.c_str());
        return false;
      }
      filesRead.push_back(sbPath);
      if (sbm.Size() <= SmallSb)
        continue;
      if (!ReadSb(r, *f, sbPath, sbm, out, names, skipped, why))
        return false;
    }
    return true;
  }
}
