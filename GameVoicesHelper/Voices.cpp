// GameVoicesHelper: the voice lines' list and their streams (Voices.h)
#include "Voices.h"
#include "Ebx.h"
#include "Audio.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

namespace voices
{
  namespace
  {
    using sb::DbCursor;
    using sb::DbEntry;
    using sb::DbStep;

    const char VoPrefix[] = "me_sound/vo/";
    const char AudioSystem[] = "sound/logic/audiosystem";
    const char Language[] = "English";

    struct Guid16
    {
      uint8_t B[16];
      bool operator<(Guid16 const& o) const { return memcmp(B, o.B, 16) < 0; }
      bool operator==(Guid16 const& o) const { return memcmp(B, o.B, 16) == 0; }
    };
    struct ChunkPlace { Guid16 Id; cas::Sha1 Sha; uint32_t Order; };
    struct EbxPlace { cas::Sha1 Sha; uint64_t Original = 0; };

    std::string Hex(uint8_t const* p, size_t n, bool upper)
    {
      char const* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
      std::string s;
      for (size_t k = 0; k < n; ++k)
      {
        s += digits[p[k] >> 4];
        s += digits[p[k] & 15];
      }
      return s;
    }

    std::string Lower(std::string s)
    {
      for (char& c : s)
        if (c >= 'A' && c <= 'Z')
          c = (char)(c - 'A' + 'a');
      return s;
    }

    bool StartsWith(std::string const& s, char const* p)
    {
      size_t n = strlen(p);
      return s.size() >= n && memcmp(s.data(), p, n) == 0;
    }

    void Utf8Of(uint32_t c, std::string& out)
    {
      if (c >= 0xD800 && c <= 0xDFFF)
        c = '?';
      if (c < 0x80)
        out += (char)c;
      else if (c < 0x800)
      {
        out += (char)(0xC0 | (c >> 6));
        out += (char)(0x80 | (c & 0x3F));
      }
      else
      {
        out += (char)(0xE0 | (c >> 12));
        out += (char)(0x80 | ((c >> 6) & 0x3F));
        out += (char)(0x80 | (c & 0x3F));
      }
    }

    // ---- the superbundles: every toc's chunks; every cas superbundle's bundles' ebx entries we want and chunks

    struct SbFile { std::wstring Toc; std::string Name, Key; bool Patch; };

    void WalkTocs(std::wstring const& dir, std::wstring const& rel, int depth, std::vector<std::wstring>& out)
    {
      std::wstring here = rel.empty() ? dir : sb::Join(dir, rel);
      for (std::wstring const& f : sb::ListDir(here, false))
        if (f.size() > 4 && CompareStringOrdinal(f.c_str() + f.size() - 4, 4, L".toc", 4, TRUE) == CSTR_EQUAL)
          out.push_back(rel.empty() ? f : sb::Join(rel, f));
      if (depth < 16)
        for (std::wstring const& d : sb::ListDir(here, true))
          WalkTocs(dir, rel.empty() ? d : sb::Join(rel, d), depth + 1, out);
    }

    class Walk
    {
    public:
      std::vector<ChunkPlace> Chunks;
      std::map<std::string, EbxPlace> Ebx;     // the wanted names, the first listing kept
      std::wstring LocToc;                     // loc/en.toc (Patch's if there)
      uint32_t Superbundles = 0;

      bool Run(sb::Roots const& r, Log const& log, std::string& why, bool* sharing)
      {
        std::map<std::string, SbFile> sides[2];
        for (int side = 0; side < 2; ++side)
        {
          std::wstring const& dir = side == 0 ? r.PatchSide : r.DataSide;
          if (dir.empty())
            continue;
          std::vector<std::wstring> tocs;
          WalkTocs(dir, std::wstring(), 0, tocs);
          for (std::wstring const& rel : tocs)
          {
            SbFile s;
            s.Toc = sb::Join(dir, rel);
            s.Name = sb::Utf8(rel.substr(0, rel.size() - 4));
            std::replace(s.Name.begin(), s.Name.end(), '\\', '/');
            s.Key = Lower(s.Name);
            s.Patch = side == 0;
            sides[side].insert(std::make_pair(s.Key, s));
          }
        }
        std::vector<SbFile const*> order;
        for (auto const& kv : sides[0])
          order.push_back(&kv.second);
        for (auto const& kv : sides[1])
          if (!sides[0].count(kv.first))
            order.push_back(&kv.second);
        for (SbFile const* f : order)
        {
          if (f->Key == "loc/en")
            LocToc = f->Toc;
          if (!ReadToc(r, *f, log, why, sharing))
            return false;
        }
        return true;
      }

    private:
      uint32_t m_Order = 0;

      bool Bad(std::string const& file, std::string const& detail, std::string& why)
      {
        why = sb::Fmt("its file %s couldn't be read (%s)", file.c_str(), detail.c_str());
        return false;
      }

      // a chunks list's entries {id, sha1}
      bool TakeChunks(DbCursor const& parent, DbEntry const& list, std::string const& file, std::string& why)
      {
        std::string detail;
        DbCursor c = parent.Enter(list);
        DbEntry one;
        DbStep s;
        while ((s = c.Next(one, detail)) == DbStep::Entry)
        {
          if (one.Kind != sb::DbObject)
            continue;
          DbCursor f = c.Enter(one);
          DbEntry x;
          DbStep xs;
          bool hasId = false, hasSha = false;
          ChunkPlace p;
          while ((xs = f.Next(x, detail)) == DbStep::Entry)
          {
            if (x.Is("id") && x.Kind == sb::DbGuid && x.Size == 16)
            {
              memcpy(p.Id.B, x.Value, 16);
              hasId = true;
            }
            else if (x.Is("sha1") && x.Kind == sb::DbSha1 && x.Size == 20)
            {
              memcpy(p.Sha.B, x.Value, 20);
              hasSha = true;
            }
          }
          if (xs == DbStep::Failed)
            return Bad(file, detail, why);
          if (hasId && hasSha)
          {
            p.Order = m_Order++;
            Chunks.push_back(p);
          }
        }
        if (s == DbStep::Failed)
          return Bad(file, detail, why);
        return true;
      }

      bool TakeEbx(DbCursor const& parent, DbEntry const& list, std::string const& file, std::string& why)
      {
        std::string detail;
        DbCursor c = parent.Enter(list);
        DbEntry one;
        DbStep s;
        while ((s = c.Next(one, detail)) == DbStep::Entry)
        {
          if (one.Kind != sb::DbObject)
            continue;
          DbCursor f = c.Enter(one);
          DbEntry x;
          DbStep xs;
          std::string name;
          EbxPlace p;
          bool hasSha = false, hasOriginal = false;
          while ((xs = f.Next(x, detail)) == DbStep::Entry)
          {
            int64_t v = 0;
            if (x.Is("name") && x.Kind == sb::DbString)
              name = x.Str();
            else if (x.Is("sha1") && x.Kind == sb::DbSha1 && x.Size == 20)
            {
              memcpy(p.Sha.B, x.Value, 20);
              hasSha = true;
            }
            else if (x.Is("originalSize") && x.Int(v) && v >= 0)
            {
              p.Original = (uint64_t)v;
              hasOriginal = true;
            }
          }
          if (xs == DbStep::Failed)
            return Bad(file, detail, why);
          if (hasSha && hasOriginal && (StartsWith(name, VoPrefix) || name == AudioSystem))
            Ebx.insert(std::make_pair(name, p));   // (the first listing stays)
        }
        if (s == DbStep::Failed)
          return Bad(file, detail, why);
        return true;
      }

      bool ReadToc(sb::Roots const& r, SbFile const& f, Log const& log, std::string& why, bool* sharing)
      {
        std::string w, detail, tocName = sb::Relative(f.Toc, r.Root);
        sb::MappedFile toc;
        if (!toc.Open(f.Toc, w, sharing))
        {
          why = sb::Fmt("its file %s %s", tocName.c_str(), w.c_str());
          return false;
        }
        DbEntry root;
        if (!sb::DbRoot(toc.Data(), toc.Size(), root, detail))
          return Bad(tocName, detail, why);
        if (root.Kind != sb::DbObject)
          return Bad(tocName, "its first entry isn't an object", why);
        bool isCas = false;
        DbCursor c = DbCursor(toc.Data(), toc.Size(), 0, toc.Size()).Enter(root);
        DbEntry e;
        DbStep s;
        while ((s = c.Next(e, detail)) == DbStep::Entry)
        {
          if (e.Is("cas"))
          {
            bool v = false;
            isCas = e.Bool(v) && v;
          }
          else if (e.Is("chunks") && e.Kind == sb::DbList && !TakeChunks(c, e, tocName, why))
            return false;
        }
        if (s == DbStep::Failed)
          return Bad(tocName, detail, why);
        toc.Close();
        ++Superbundles;
        if (!isCas)
          return true;
        std::wstring sbPath = f.Toc.substr(0, f.Toc.size() - 4) + L".sb";
        if (!sb::IsFile(sbPath))
        {
          log(sb::Fmt("superbundle %s (%s side): its sb isn't there", f.Name.c_str(), f.Patch ? "Patch" : "Data"));
          return true;
        }
        sb::MappedFile m;
        std::string sbName = sb::Relative(sbPath, r.Root);
        if (!m.Open(sbPath, w, sharing))
        {
          why = sb::Fmt("its file %s %s", sbName.c_str(), w.c_str());
          return false;
        }
        if (m.Size() <= sb::SmallSb)
          return true;
        if (!sb::DbRoot(m.Data(), m.Size(), root, detail))
          return Bad(sbName, detail, why);
        if (root.Kind != sb::DbObject)
          return Bad(sbName, "its first entry isn't an object", why);
        DbCursor top = DbCursor(m.Data(), m.Size(), 0, m.Size()).Enter(root);
        while ((s = top.Next(e, detail)) == DbStep::Entry)
        {
          if (!e.Is("bundles") || e.Kind != sb::DbList)
            continue;
          DbCursor bundles = top.Enter(e);
          DbEntry b;
          DbStep bs;
          while ((bs = bundles.Next(b, detail)) == DbStep::Entry)
          {
            if (b.Kind != sb::DbObject)
              continue;
            DbCursor fields = bundles.Enter(b);
            DbEntry x;
            DbStep xs;
            while ((xs = fields.Next(x, detail)) == DbStep::Entry)
            {
              if (x.Kind != sb::DbList)
                continue;
              if (x.Is("ebx") && !TakeEbx(fields, x, sbName, why))
                return false;
              if (x.Is("chunks") && !TakeChunks(fields, x, sbName, why))
                return false;
            }
            if (xs == DbStep::Failed)
              return Bad(sbName, detail, why);
          }
          if (bs == DbStep::Failed)
            return Bad(sbName, detail, why);
        }
        if (s == DbStep::Failed)
          return Bad(sbName, detail, why);
        return true;
      }
    };

    bool RebuildAll(cas::Catalog const& c, cas::Sha1 const& sha, uint64_t size, std::vector<uint8_t>& out, std::string& why)
    {
      out.clear();
      if (size > (256ull << 20))
      {
        why = "it is larger than 256 MB";
        return false;
      }
      out.reserve((size_t)size);
      cas::Fail fail;
      return cas::Rebuild(c, sha, size, [&](uint8_t const* p, size_t n) { out.insert(out.end(), p, p + n); return true; },
        fail, why);
    }

    // ---- the loc database: the text table (chunk 0x39000) and the histogram (0x39001)
    struct LocDb
    {
      std::map<uint32_t, std::pair<size_t, size_t>> Texts;   // id hash -> place in A
      std::vector<uint8_t> A;
      std::vector<uint16_t> Table;
    };

    bool LoadLoc(sb::Roots const& r, std::wstring const& toc, cas::Catalog const& cat, std::vector<cas::Sha1> const& shas,
      LocDb& db, std::string& why)
    {
      (void)toc;
      std::vector<uint8_t> B;
      bool haveA = false, haveB = false;
      for (cas::Sha1 const& s : shas)
      {
        uint64_t size = 0;
        std::vector<uint8_t> d;
        if (!LogicalSize(cat, s, size, why) || !RebuildAll(cat, s, size, d, why))
        {
          why = "a chunk of loc/en couldn't be read (" + why + ")";
          return false;
        }
        if (d.size() >= 4 && d[0] == 0x00 && d[1] == 0x90 && d[2] == 0x03 && d[3] == 0x00 && !haveA)
        {
          db.A.swap(d);
          haveA = true;
        }
        else if (d.size() >= 4 && d[0] == 0x01 && d[1] == 0x90 && d[2] == 0x03 && d[3] == 0x00 && !haveB)
        {
          B.swap(d);
          haveB = true;
        }
      }
      (void)r;
      if (!haveA)
      {
        why = "loc/en has no text table";
        return false;
      }
      auto u32 = [](uint8_t const* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); };
      std::vector<uint8_t> const& A = db.A;
      if (A.size() < 20)
      {
        why = "loc/en's text table is too short";
        return false;
      }
      uint32_t n = u32(&A[8]), off = u32(&A[12]), soff = u32(&A[16]);
      uint64_t entries = 8ull + off;
      if (entries + 8ull * n > A.size() || 8ull + soff > A.size())
      {
        why = "loc/en's text table runs past its end";
        return false;
      }
      for (uint32_t i = 0; i < n; ++i)
      {
        uint32_t h = u32(&A[(size_t)entries + 8 * i]), o = u32(&A[(size_t)entries + 8 * i + 4]);
        size_t at = 8 + (size_t)soff + o;
        if (at >= A.size())
          continue;
        void const* z = memchr(&A[at], 0, A.size() - at);
        if (!z)
          continue;
        db.Texts.insert(std::make_pair(h, std::make_pair(at, (size_t)((uint8_t const*)z - &A[at]))));
      }
      if (haveB && B.size() >= 12 + 256)
        for (size_t p = 12 + 256; p + 2 <= B.size(); p += 2)
          db.Table.push_back((uint16_t)(B[p] | (B[p + 1] << 8)));
      return true;
    }

    std::string Clean(std::string s)
    {
      for (char& c : s)
        if (c == '\t' || c == '\n' || c == '\r')
          c = ' ';
      return s;
    }
  }

  bool ParseSha(std::string const& hex, cas::Sha1& s)
  {
    if (hex.size() != 40)
      return false;
    for (size_t k = 0; k < 20; ++k)
    {
      int v = 0;
      for (int j = 0; j < 2; ++j)
      {
        char c = hex[2 * k + j];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0)
          return false;
        v = v * 16 + d;
      }
      s.B[k] = (uint8_t)v;
    }
    return true;
  }

  uint32_t TextIdHash(std::string const& id)
  {
    uint32_t h = 0xFFFFFFFFu;
    for (char c : id)
    {
      uint8_t b = (uint8_t)c;
      if (b >= 'a' && b <= 'z')
        b = (uint8_t)(b - 'a' + 'A');
      h = h * 33 + b;
    }
    return h;
  }

  std::string LocText(uint8_t const* raw, size_t n, std::vector<uint16_t> const& tab)
  {
    std::string out;
    size_t i = 0;
    while (i < n)
    {
      uint8_t b = raw[i];
      if (b < 0x80)
      {
        out += (char)b;
        ++i;
        continue;
      }
      size_t k1 = (size_t)b - 0x80;
      uint32_t v = k1 < tab.size() ? tab[k1] : 0;
      if (v >= 0x20)
      {
        Utf8Of(v, out);
        ++i;
        continue;
      }
      // (a lead: the next byte picks from its page)
      if (v == 0 || i + 1 >= n || raw[i + 1] < 0x80)
      {
        out += '?';
        ++i;
        continue;
      }
      size_t k = (size_t)(v - 1) * 128 + raw[i + 1] - 0x80;
      if (k >= tab.size() || tab[k] < 0x20)
        out += '?';
      else
        Utf8Of(tab[k], out);
      i += 2;
    }
    return out;
  }

  bool LogicalSize(cas::Catalog const& c, cas::Sha1 const& sha, uint64_t& size, std::string& why)
  {
    size = 0;
    cas::Place at;
    cas::Sha1 base, delta;
    if (!c.Full(sha, at))
    {
      why = c.Delta(sha, base, delta) ? "it is stored as a patch, which the voices' reader doesn't take" :
        sb::Fmt("its data (%s) isn't in the game's catalogs", sha.Hex().c_str());
      return false;
    }
    cas::detail::MappedRange m;
    if (m.Open(at.File, at.Offset + at.Size) != cas::detail::MappedRange::Ok)
    {
      why = sb::Fmt("its cas file couldn't be opened (error %lu)", m.Error);
      return false;
    }
    uint64_t p = at.Offset, end = at.Offset + at.Size;
    while (p < end)
    {
      uint8_t h[8];
      if (end - p < 8 || !m.Copy(p, h, 8))
      {
        why = "its data ends inside a block's header";
        return false;
      }
      uint32_t n = ((uint32_t)h[0] << 24) | ((uint32_t)h[1] << 16) | ((uint32_t)h[2] << 8) | h[3];
      uint32_t kind = ((uint32_t)h[4] << 8) | h[5], stored = ((uint32_t)h[6] << 8) | h[7];
      p += 8 + ((kind >> 8) == 0 ? (uint64_t)n : (uint64_t)stored);
      size += n;
    }
    if (p != end)
    {
      why = "its blocks run past its end";
      return false;
    }
    return true;
  }

  bool ReadStream(cas::Catalog const& c, cas::Sha1 const& sha, uint64_t at, std::vector<uint8_t>& out,
    cas::Fail& fail, std::string& why)
  {
    out.clear();
    fail = cas::Fail::None;
    uint64_t size = 0;
    if (!LogicalSize(c, sha, size, why))
    {
      fail = cas::Fail::Missing;
      return false;
    }
    if (at >= size)
    {
      why = sb::Fmt("the line's sound starts at %llu, past its chunk's %llu bytes", (unsigned long long)at,
        (unsigned long long)size);
      fail = cas::Fail::Sizes;
      return false;
    }
    audio::SpsScan scan;
    uint64_t pos = 0;
    int state = 0;
    std::string bad;
    bool ok = cas::Rebuild(c, sha, size, [&](uint8_t const* p, size_t n)
    {
      if (pos + n <= at)
      {
        pos += n;
        return true;
      }
      size_t skip = pos < at ? (size_t)(at - pos) : 0;
      pos += n;
      out.insert(out.end(), p + skip, p + n);
      state = scan.Step(out.data(), out.size(), bad);
      if (state == 0 && out.size() > MaxStreamBytes)
      {
        state = -1;
        bad = "the line's sound stream is larger than 64 MB";
      }
      return state == 0;
    }, fail, why);
    if (state == 1)
    {
      out.resize(scan.End);
      fail = cas::Fail::None;
      why.clear();
      return true;
    }
    if (state < 0)
    {
      fail = cas::Fail::Sizes;
      why = bad;
      return false;
    }
    if (ok)
    {
      fail = cas::Fail::Sizes;
      why = "the chunk ends before the line's sound stream does";
    }
    return false;
  }

  bool BuildList(sb::Roots const& r, std::vector<Row>& rows, ListStats& st, Log const& log, std::string& why, bool* sharing)
  {
    rows.clear();
    st = ListStats();
    Walk w;
    if (!w.Run(r, log, why, sharing))
      return false;
    st.Superbundles = w.Superbundles;
    // (the chunks by id, the first listing kept: Patch's superbundles first)
    std::sort(w.Chunks.begin(), w.Chunks.end(), [](ChunkPlace const& a, ChunkPlace const& b)
      { return a.Id == b.Id ? a.Order < b.Order : a.Id < b.Id; });
    w.Chunks.erase(std::unique(w.Chunks.begin(), w.Chunks.end(), [](ChunkPlace const& a, ChunkPlace const& b)
      { return a.Id == b.Id; }), w.Chunks.end());
    auto chunkOf = [&](uint8_t const* id, cas::Sha1& sha)
    {
      ChunkPlace key;
      memcpy(key.Id.B, id, 16);
      auto it = std::lower_bound(w.Chunks.begin(), w.Chunks.end(), key, [](ChunkPlace const& a, ChunkPlace const& b)
        { return a.Id < b.Id; });
      if (it == w.Chunks.end() || !(it->Id == key.Id))
        return false;
      sha = it->Sha;
      return true;
    };
    auto sys = w.Ebx.find(AudioSystem);
    if (sys == w.Ebx.end())
    {
      why = "the game's audio system (sound/logic/audiosystem) isn't listed";
      return false;
    }
    // loc/en's chunks (from its toc)
    std::vector<cas::Sha1> locShas;
    if (!w.LocToc.empty())
    {
      sb::MappedFile toc;
      std::string ww, detail;
      DbEntry root;
      if (toc.Open(w.LocToc, ww, sharing) && sb::DbRoot(toc.Data(), toc.Size(), root, detail) && root.Kind == sb::DbObject)
      {
        DbCursor c = DbCursor(toc.Data(), toc.Size(), 0, toc.Size()).Enter(root);
        DbEntry e;
        while (c.Next(e, detail) == DbStep::Entry)
          if (e.Is("chunks") && e.Kind == sb::DbList)
          {
            DbCursor l = c.Enter(e);
            DbEntry one;
            while (l.Next(one, detail) == DbStep::Entry)
            {
              if (one.Kind != sb::DbObject)
                continue;
              DbCursor f = l.Enter(one);
              DbEntry x;
              while (f.Next(x, detail) == DbStep::Entry)
                if (x.Is("sha1") && x.Kind == sb::DbSha1 && x.Size == 20)
                {
                  cas::Sha1 s;
                  memcpy(s.B, x.Value, 20);
                  locShas.push_back(s);
                }
            }
          }
      }
    }
    std::vector<cas::Sha1> wanted;
    for (auto const& kv : w.Ebx)
      wanted.push_back(kv.second.Sha);
    wanted.insert(wanted.end(), locShas.begin(), locShas.end());
    cas::Catalog cat;
    if (!cat.Load(r, wanted, why, sharing))
      return false;

    // the languages: AudioLanguage instances of the audio system, by their GUID
    std::map<Guid16, std::string> languages;
    {
      std::vector<uint8_t> d;
      ebx::File f;
      if (!RebuildAll(cat, sys->second.Sha, sys->second.Original, d, why) || !f.Parse(d.data(), d.size(), why))
      {
        why = "the game's audio system couldn't be read (" + why + ")";
        return false;
      }
      uint32_t lang = ebx::NameHash("AudioLanguage");
      for (size_t k = 0; k < f.Instances().size(); ++k)
      {
        if (f.InstanceTypeHash(k) != lang || !f.Instances()[k].HasGuid)
          continue;
        std::string name;
        bool null = false;
        if (f.InstanceObj(k).Str("Name", name, null) && !null)
        {
          Guid16 g;
          memcpy(g.B, f.Instances()[k].Guid, 16);
          languages[g] = name;
        }
      }
    }

    LocDb loc;
    bool haveLoc = !locShas.empty() && LoadLoc(r, w.LocToc, cat, locShas, loc, why);
    if (!haveLoc)
    {
      log("subtitles: " + (locShas.empty() ? std::string("loc/en isn't listed") : why) + "; the lines are listed without them");
      why.clear();
    }

    uint32_t waveHash = ebx::NameHash("SoundWaveAsset");
    std::vector<uint8_t> d;
    for (auto const& kv : w.Ebx)
    {
      std::string const& name = kv.first;
      if (!StartsWith(name, VoPrefix))
        continue;
      std::string e;
      ebx::File f;
      if (!RebuildAll(cat, kv.second.Sha, kv.second.Original, d, e) || !f.Parse(d.data(), d.size(), e))
      {
        ++st.Damaged;
        log(name + ": couldn't be read (" + e + ")");
        continue;
      }
      if (f.Instances().empty() || f.InstanceTypeHash(0) != waveHash)
      {
        ++st.NotWaves;
        continue;
      }
      ++st.Waves;
      ebx::Obj wave = f.InstanceObj(0);
      std::string guid = f.Instances()[0].HasGuid ? Hex(f.Instances()[0].Guid, 16, true) : std::string(32, '0');
      ebx::Arr chunks, rv, locs, segs, sids, subs;
      int64_t channels = 0;
      if (!wave.Array("Chunks", chunks) || !wave.Array("RuntimeVariations", rv) || !wave.Array("Segments", segs) ||
        !wave.Int("ChannelCount", channels))
      {
        ++st.Damaged;
        log(name + ": its wave fields aren't all there");
        continue;
      }
      bool hasLoc = wave.Array("Localization", locs);
      wave.Array("SubtitleStringIds", sids);
      wave.Array("Subtitles", subs);
      struct L { std::string Lang; uint32_t First, Count; };
      std::vector<L> ls;
      if (!hasLoc || locs.Count() == 0)
        ls.push_back(L{ "(none)", 0, rv.Count() });
      else
        for (uint32_t k = 0; k < locs.Count(); ++k)
        {
          ebx::Obj o;
          int64_t first = 0, count = 0;
          int kind = 0;
          uint32_t idx = 0;
          if (!locs.AtObj(k, o) || !o.Int("FirstVariationIndex", first) || !o.Int("VariationCount", count) ||
            !o.Ref("Language", kind, idx) || first < 0 || count < 0)
          {
            ls.clear();
            break;
          }
          std::string lang = "(none)";
          if (kind == 1)
          {
            lang = "?";
            if (idx < f.Imports().size())
            {
              Guid16 g;
              memcpy(g.B, f.Imports()[idx].Inst, 16);
              auto it = languages.find(g);
              if (it != languages.end())
                lang = it->second;
            }
          }
          else if (kind == 2)
            lang = "?";
          ls.push_back(L{ lang, (uint32_t)first, (uint32_t)count });
        }
      if (ls.empty())
      {
        ++st.Damaged;
        log(name + ": its localization doesn't read");
        continue;
      }
      bool waveBad = false;
      std::vector<Row> mine;
      for (L const& l : ls)
      {
        if (l.Lang != Language && l.Lang != "(none)")
        {
          st.OtherLanguages += l.Count;
          continue;
        }
        for (uint32_t vi = l.First; vi < l.First + l.Count && !waveBad; ++vi)
        {
          ebx::Obj v, c;
          int64_t ci = 0, fs = 0, sc = 0, fsub = 0, subc = 0;
          uint8_t id[16];
          if (!rv.AtObj(vi, v) || !v.Int("ChunkIndex", ci) || !v.Int("FirstSegmentIndex", fs) ||
            !v.Int("SegmentCount", sc) || ci < 0 || !chunks.AtObj((uint32_t)ci, c) || !c.Guid("ChunkId", id) ||
            fs < 0 || sc <= 0 || (uint64_t)fs >= segs.Count())
          {
            waveBad = true;
            break;
          }
          v.Int("FirstSubtitleIndex", fsub);
          v.Int("SubtitleCount", subc);
          Row row;
          row.Name = name;
          row.Guid = guid;
          row.Index = vi;
          row.Key = guid + "." + std::to_string(vi);
          size_t a = name.find('/', strlen(VoPrefix));
          row.Category = name.substr(strlen(VoPrefix), a == std::string::npos ? std::string::npos : a - strlen(VoPrefix));
          row.Variation = vi - l.First + 1;
          row.Variations = l.Count;
          row.Channels = (uint32_t)channels;
          // (its first segment: the stream a decode reads; a wave of more segments plays them in turn in the game)
          ebx::Obj seg;
          float len = 0;
          int64_t off = 0;
          if (!segs.AtObj((uint32_t)fs, seg) || !seg.F32("SegmentLength", len) || !seg.Int("SamplesOffset", off) ||
            off < 0 || off > 0xFFFFFFFFll)
          {
            waveBad = true;
            break;
          }
          row.At = (uint32_t)off;
          row.Seconds = len;
          if (sc > 1)
            ++st.MoreSegments;
          cas::Sha1 sha;
          if (!chunkOf(id, sha))
          {
            ++st.NoChunk;
            log(name + sb::Fmt(" variation %u: its chunk %s isn't listed", vi, Hex(id, 16, true).c_str()));
            continue;
          }
          row.Chunk = sha.Hex();
          std::vector<std::string> texts;
          for (int64_t k = fsub; k < fsub + subc && k >= 0 && (uint64_t)k < subs.Count(); ++k)
          {
            ebx::Obj s;
            int64_t si = 0;
            std::string sid;
            bool null = false;
            if (!subs.AtObj((uint32_t)k, s) || !s.Int("StringIndex", si) || si < 0 || (uint64_t)si >= sids.Count())
              continue;
            if (!sids.AtStr((uint32_t)si, sid, null) || null)
              continue;
            auto it = loc.Texts.find(TextIdHash(sid));
            if (it == loc.Texts.end())
            {
              ++st.MissingTexts;
              texts.push_back("?");
            }
            else
              texts.push_back(LocText(&loc.A[it->second.first], it->second.second, loc.Table));
          }
          for (size_t k = 0; k < texts.size(); ++k)
            row.Text += (k ? " | " : "") + texts[k];
          row.Text = Clean(row.Text);
          if (!row.Text.empty())
            ++st.WithText;
          mine.push_back(row);
        }
      }
      if (waveBad)
      {
        ++st.Damaged;
        log(name + ": a variation of it doesn't read");
        continue;
      }
      rows.insert(rows.end(), mine.begin(), mine.end());
    }

    // the files' names: the name's last part, its folder's before it when another wave has that last part too
    std::map<std::string, std::set<std::string>> byLast;
    auto lastOf = [](std::string const& n) { size_t s = n.rfind('/'); return s == std::string::npos ? n : n.substr(s + 1); };
    auto parentLast = [](std::string const& n)
    {
      size_t s = n.rfind('/');
      if (s == std::string::npos || s == 0)
        return n;
      size_t p = n.rfind('/', s - 1);
      return n.substr(p == std::string::npos ? 0 : p + 1, s - (p == std::string::npos ? 0 : p + 1)) + "_" + n.substr(s + 1);
    };
    for (Row const& row : rows)
      byLast[Lower(lastOf(row.Name))].insert(row.Name);
    std::map<std::string, int> used;
    for (Row& row : rows)
    {
      std::string base = byLast[Lower(lastOf(row.Name))].size() > 1 ? parentLast(row.Name) : lastOf(row.Name);
      if (base != lastOf(row.Name))
        ++st.Renamed;
      row.File = "Game - " + base + (row.Variations > 1 ? " #" + std::to_string(row.Variation) : std::string()) + ".wav";
      ++used[Lower(row.File)];
    }
    for (Row& row : rows)
      if (used[Lower(row.File)] > 1)
        row.File = row.File.substr(0, row.File.size() - 4) + " v" + std::to_string(row.Index) + " " + row.Guid.substr(0, 8) + ".wav";
    std::set<std::string> seen;
    for (Row const& row : rows)
      if (!seen.insert(Lower(row.File)).second)
      {
        why = "two lines got one file name (" + row.File + ")";
        return false;
      }
    return true;
  }

  std::string ListText(std::vector<Row> const& rows)
  {
    std::string s = sb::Fmt("%s\tlist\t1\t%s\t%u\n", ListMagic, Language, (unsigned)rows.size());
    for (Row const& r : rows)
    {
      char sec[32];
      _snprintf_s(sec, sizeof(sec), _TRUNCATE, "%.3f", r.Seconds);
      s += r.Key + "\t" + r.File + "\t" + r.Name + "\t" + r.Category + "\t" + std::to_string(r.Variation) + "\t" +
        std::to_string(r.Variations) + "\t" + std::to_string(r.Channels) + "\t" + sec + "\t" + r.Chunk + "\t" +
        std::to_string(r.At) + "\t" + r.Text + "\n";
    }
    return s;
  }
}
