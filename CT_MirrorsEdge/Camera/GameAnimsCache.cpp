#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "GameAnimsCache.h"
#include <Windows.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <exception>
#include <new>
#include <unordered_map>

// See GameAnimsCache.h and GameAnimsFormat.h. Written from the design's format (final.md section 5) alone.
// Little-endian only (x86/x64): the records are copied to and from the files as they lie in memory.

namespace gaf = game_anims_format;

// ------------------------------------------------------------------------------------------------------------------
// game_anims_format: CRC-32, the groups
// ------------------------------------------------------------------------------------------------------------------
namespace
{
  // zlib's CRC-32 (reflected polynomial 0xEDB88320), read 8 bytes at a time: T[0] is the byte table, T[s][i] the CRC
  // of byte i followed by s zero bytes. Built by the compiler, so there's nothing to set up at run time.
  struct CrcTables
  {
    uint32_t T[8][256];
  };

  constexpr CrcTables MakeCrcTables()
  {
    CrcTables t{};
    for (uint32_t i = 0; i < 256; ++i)
    {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k)
        c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
      t.T[0][i] = c;
    }
    for (int s = 1; s < 8; ++s)
      for (uint32_t i = 0; i < 256; ++i)
        t.T[s][i] = (t.T[s - 1][i] >> 8) ^ t.T[0][t.T[s - 1][i] & 0xFFu];
    return t;
  }

  constexpr CrcTables g_Crc = MakeCrcTables();

  // The groups' keywords (design 4.8), matched on the lower-cased name in this order.
  enum KeywordRule : uint8_t
  {
    Anywhere = 0,       // a substring
    Prefix = 1,         // "^...": the name starts with it
    RunNotRunner = 2    // "run" not followed by "ner"
  };

  struct Keyword
  {
    char const* Text;
    uint8_t Group;
    uint8_t Rule;
  };

  const Keyword g_Keywords[] = {
    { "idle", 0, Anywhere },
    { "walk", 1, Anywhere }, { "patrol", 1, Anywhere },
    { "jog", 2, Anywhere }, { "run", 2, RunNotRunner }, { "sprint", 2, Anywhere },
    { "sit", 3, Anywhere },
    { "lean", 4, Anywhere },
    { "talk", 5, Anywhere }, { "vo_", 5, Prefix }, { "gesture", 5, Anywhere }, { "conversation", 5, Anywhere },
    { "briefing", 5, Anywhere },
    { "greet", 6, Anywhere },
    { "point", 7, Anywhere },
    { "melee", 8, Anywhere }, { "attack", 8, Anywhere }, { "combo", 8, Anywhere }, { "finisher", 8, Anywhere },
    { "takedown", 8, Anywhere }, { "punch", 8, Anywhere }, { "kick", 8, Anywhere }, { "baton", 8, Anywhere },
    { "beatdown", 8, Anywhere }, { "fighter", 8, Anywhere }, { "hit", 8, Anywhere }, { "stumble", 8, Anywhere },
    { "aim", 9, Anywhere }, { "fire", 9, Anywhere }, { "reload", 9, Anywhere }, { "shoot", 9, Anywhere },
    { "death", 10, Anywhere }, { "die", 10, Anywhere },
    { "vault", 11, Anywhere }, { "climb", 11, Anywhere }, { "jump", 11, Anywhere }, { "hang", 11, Anywhere },
    { "ladder", 11, Anywhere }, { "pipe", 11, Anywhere }, { "wallrun", 11, Anywhere }, { "balance", 11, Anywhere },
    { "slide", 11, Anywhere }, { "roll", 11, Anywhere }, { "swing", 11, Anywhere }, { "monkey", 11, Anywhere },
    { "zipline", 11, Anywhere }, { "fall", 11, Anywhere },
    { "magrope", 12, Anywhere },
    { "helicopter", 13, Anywhere }, { "heli", 13, Anywhere }, { "vtol", 13, Anywhere }, { "rappel", 13, Anywhere },
    { "face_", 14, Prefix }, { "eyelid", 14, Anywhere }, { "eyes", 14, Anywhere }, { "lips", 14, Anywhere },
    { "poselibrary", 14, Anywhere },
    { "door", 15, Anywhere }, { "vent", 15, Anywhere }, { "interact", 15, Anywhere }, { "delivery", 15, Anywhere },
    { "give", 15, Anywhere }, { "receive", 15, Anywhere }, { "button", 15, Anywhere },
    { "loco", 16, Anywhere }, { "turn", 16, Anywhere }, { "start", 16, Anywhere }, { "stop", 16, Anywhere },
  };

  inline unsigned char LowerAscii(char c)
  {
    unsigned char u = static_cast<unsigned char>(c);
    return (u >= 'A' && u <= 'Z') ? static_cast<unsigned char>(u + ('a' - 'A')) : u;
  }

  // name[at, at + n) lower-cased == word (already lower case); the caller keeps at + n inside the name.
  bool SameAt(char const* name, size_t at, char const* word, size_t n)
  {
    for (size_t j = 0; j < n; ++j)
      if (LowerAscii(name[at + j]) != static_cast<unsigned char>(word[j]))
        return false;
    return true;
  }
}

namespace game_anims_format
{
  char const* const GroupNames[GroupCount] = {
    "Idles", "Walks", "Runs", "Sits", "Leans", "Talk and dialog", "Greetings", "Pointing", "Fights", "Aim and shoot",
    "Deaths", "Climbs, jumps, hangs", "MagRope", "Vehicles", "Faces", "Doors and things", "Turns, starts, stops", "Other"
  };

  uint32_t GroupsOf(char const* name)
  {
    const uint32_t other = 1u << (GroupCount - 1);
    if (!name)
      return other;
    const size_t len = std::strlen(name);
    uint32_t bits = 0;
    for (Keyword const& k : g_Keywords)
    {
      const uint32_t bit = 1u << k.Group;
      if (bits & bit)
        continue;
      const size_t n = std::strlen(k.Text);
      if (n > len)
        continue;
      if (k.Rule == Prefix)
      {
        if (SameAt(name, 0, k.Text, n))
          bits |= bit;
        continue;
      }
      for (size_t i = 0; i + n <= len; ++i)
      {
        if (!SameAt(name, i, k.Text, n))
          continue;
        if (k.Rule == RunNotRunner && i + n + 3 <= len && SameAt(name, i + n, "ner", 3))
          continue;   // "runner": look for another "run"
        bits |= bit;
        break;
      }
    }
    return bits ? bits : other;
  }

  uint32_t Crc32(void const* data, size_t bytes, uint32_t crc)
  {
    if (!data || !bytes)
      return crc;
    uint8_t const* p = static_cast<uint8_t const*>(data);
    uint32_t c = ~crc;
    while (bytes && (reinterpret_cast<uintptr_t>(p) & 7u))
    {
      c = g_Crc.T[0][(c ^ *p++) & 0xFFu] ^ (c >> 8);
      --bytes;
    }
    while (bytes >= 8)
    {
      uint32_t a, b;
      std::memcpy(&a, p, 4);
      std::memcpy(&b, p + 4, 4);
      a ^= c;
      c = g_Crc.T[7][a & 0xFFu] ^ g_Crc.T[6][(a >> 8) & 0xFFu] ^ g_Crc.T[5][(a >> 16) & 0xFFu] ^ g_Crc.T[4][a >> 24] ^
          g_Crc.T[3][b & 0xFFu] ^ g_Crc.T[2][(b >> 8) & 0xFFu] ^ g_Crc.T[1][(b >> 16) & 0xFFu] ^ g_Crc.T[0][b >> 24];
      p += 8;
      bytes -= 8;
    }
    while (bytes)
    {
      c = g_Crc.T[0][(c ^ *p++) & 0xFFu] ^ (c >> 8);
      --bytes;
    }
    return ~c;
  }
}

// ------------------------------------------------------------------------------------------------------------------
// Shared pieces: texts, files, the index's checks
// ------------------------------------------------------------------------------------------------------------------
namespace
{
  using game_anims_cache::Fault;
  using game_anims_cache::Outcome;
  using game_anims_cache::IndexHeader;
  using game_anims_cache::BankRec;
  using game_anims_cache::StampRec;
  using game_anims_cache::RowRec;
  using game_anims_cache::ClipsHeader;
  using game_anims_cache::BlobHeader;
  using game_anims_cache::BlobChannel;
  using game_anims_cache::IndexCap;

  const char IndexMagic[8] = { 'M', 'E', 'C', 'G', 'A', 'I', '1', '\0' };
  const char ClipsMagic[8] = { 'M', 'E', 'C', 'G', 'A', 'D', '1', '\0' };

  // The UI's texts (design U20 and U52); the others follow their style.
  const char* const TextIndexCheck = "index.bin: its check doesn't match";
  const char* const TextIndexNotOurs = "index.bin isn't a list of the tools'";
  const char* const TextIndexShort = "index.bin is cut short";
  const char* const TextClipsMissing = "clips.bin is missing";
  const char* const TextClipsOtherReading = "clips.bin is from another reading";
  const char* const TextBlobDamaged = "its data in clips.bin is damaged (its check doesn't match): Read them again";
  const char* const TextBlobOtherReading = "clips.bin is from another reading than the list: Read them again";
  const char* const TextMemory = "out of memory";
  const char* const TextInternal = "internal error";   // short enough not to allocate inside a catch

  std::string Printf(char const* fmt, ...)
  {
    char buf[512];
    va_list a;
    va_start(a, fmt);
    const int n = std::vsnprintf(buf, sizeof buf, fmt, a);
    va_end(a);
    if (n <= 0)
      return std::string();
    const size_t len = static_cast<size_t>(n) < sizeof buf ? static_cast<size_t>(n) : sizeof buf - 1;
    return std::string(buf, len);
  }

  // The bytes of a string of `size` bytes kept under a cap: all of them when it fits, else cap or up to 3 fewer, never
  // inside a UTF-8 character (the cut goes before the lead byte of one its last bytes would split)
  size_t KeptBytes(char const* s, size_t size, size_t cap)
  {
    if (size <= cap)
      return size;
    size_t n = cap;
    for (int k = 0; k < 3 && n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0u) == 0x80u; ++k)
      --n;
    return n;
  }

  // s cut to a cap as KeptBytes says: itself when it fits
  std::string const& CutString(std::string const& s, std::string& cut, size_t cap)
  {
    const size_t n = KeptBytes(s.data(), s.size(), cap);
    if (n == s.size())
      return s;
    cut.assign(s, 0, n);
    return cut;
  }

  bool Refuse(Outcome& o, std::string& why, Fault f, std::string const& text, std::string const& detail = std::string())
  {
    o.Code = f;
    o.Detail = detail;
    why = text;
    return false;
  }

  // Inside a catch: assignments of short literals that can't allocate.
  bool CaughtMemory(Outcome& o, std::string& why)
  {
    o.Code = Fault::Memory;
    o.Detail.clear();
    why = TextMemory;
    return false;
  }

  bool CaughtOther(Outcome& o, std::string& why)
  {
    o.Code = Fault::Internal;
    o.Detail.clear();
    why = TextInternal;
    return false;
  }

  struct Handle
  {
    HANDLE H = INVALID_HANDLE_VALUE;
    Handle() = default;
    explicit Handle(HANDLE h) : H(h) {}
    Handle(Handle const&) = delete;
    Handle& operator=(Handle const&) = delete;
    ~Handle() { Close(); }
    bool Ok() const { return H != INVALID_HANDLE_VALUE; }
    BOOL Close()
    {
      BOOL ok = TRUE;
      if (H != INVALID_HANDLE_VALUE)
        ok = CloseHandle(H);
      H = INVALID_HANDLE_VALUE;
      return ok;
    }
  };

  bool IsMissing(DWORD e)
  {
    return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND;
  }

  // Reads until `bytes` or the end of the file; got says how far it came.
  bool ReadUpTo(HANDLE h, void* to, uint64_t bytes, uint64_t& got, DWORD& err)
  {
    got = 0;
    err = 0;
    uint8_t* p = static_cast<uint8_t*>(to);
    while (got < bytes)
    {
      const uint64_t left = bytes - got;
      const DWORD want = left > (1u << 24) ? (1u << 24) : static_cast<DWORD>(left);
      DWORD n = 0;
      if (!ReadFile(h, p + got, want, &n, nullptr))
      {
        err = GetLastError();
        return false;
      }
      if (n == 0)
        break;
      got += n;
    }
    return true;
  }

  bool WriteAll(HANDLE h, void const* from, uint64_t bytes, DWORD& err)
  {
    err = 0;
    uint8_t const* p = static_cast<uint8_t const*>(from);
    while (bytes)
    {
      const DWORD want = bytes > (1u << 24) ? (1u << 24) : static_cast<DWORD>(bytes);
      DWORD n = 0;
      if (!WriteFile(h, p, want, &n, nullptr))
      {
        err = GetLastError();
        return false;
      }
      if (n == 0)
      {
        err = ERROR_WRITE_FAULT;
        return false;
      }
      p += n;
      bytes -= n;
    }
    return true;
  }

  bool SeekTo(HANDLE h, uint64_t at, DWORD& err)
  {
    LARGE_INTEGER li;
    li.QuadPart = static_cast<LONGLONG>(at);
    if (SetFilePointerEx(h, li, nullptr, FILE_BEGIN))
      return true;
    err = GetLastError();
    return false;
  }

  bool SizeOf(HANDLE h, uint64_t& size, DWORD& err)
  {
    LARGE_INTEGER li;
    if (!GetFileSizeEx(h, &li))
    {
      err = GetLastError();
      return false;
    }
    size = static_cast<uint64_t>(li.QuadPart);
    return true;
  }

  // The file's own name (the part after the last slash), as UTF-8, for the writers' texts.
  std::string LeafName(std::wstring const& path)
  {
    const size_t cut = path.find_last_of(L"\\/");
    std::wstring leaf = cut == std::wstring::npos ? path : path.substr(cut + 1);
    if (leaf.empty() || leaf.size() > 0x7FFFFFFF)
      return "the file";
    const int n = WideCharToMultiByte(CP_UTF8, 0, leaf.c_str(), static_cast<int>(leaf.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0)
      return "the file";
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, leaf.c_str(), static_cast<int>(leaf.size()), &s[0], n, nullptr, nullptr);
    return s;
  }

  template <class T> T At(uint8_t const* p, uint64_t offset)
  {
    T v;
    std::memcpy(&v, p + offset, sizeof v);
    return v;
  }

  // index.bin's header: from its first `got` bytes (all of it when the file has 128 or more) and the file's size.
  bool CheckIndexHead(uint8_t const* p, uint64_t got, uint64_t fileSize, std::string& why, Outcome& o)
  {
    if (got < sizeof(IndexHeader))
    {
      const size_t n = got < sizeof IndexMagic ? static_cast<size_t>(got) : sizeof IndexMagic;
      if (std::memcmp(p, IndexMagic, n) == 0)
        return Refuse(o, why, Fault::CutShort, TextIndexShort, Printf("%llu bytes, under its header's 128",
          static_cast<unsigned long long>(fileSize)));
      return Refuse(o, why, Fault::NotOurs, TextIndexNotOurs, "its magic");
    }
    IndexHeader h;
    std::memcpy(&h, p, sizeof h);
    if (std::memcmp(h.Magic, IndexMagic, sizeof IndexMagic) != 0)
      return Refuse(o, why, Fault::NotOurs, TextIndexNotOurs, "its magic");
    if (h.FormatVersion != gaf::FormatVersion)
      return Refuse(o, why, Fault::OtherFormat, Printf("index.bin was made by another version of the tools (its format %u, this one reads %u)",
        h.FormatVersion, gaf::FormatVersion));
    if (gaf::Crc32(p, offsetof(IndexHeader, HeaderCrc)) != h.HeaderCrc)
      return Refuse(o, why, Fault::CheckFailed, TextIndexCheck, "its header's CRC");
    if (h.DecoderVersion > gaf::DecoderVersion)
      return Refuse(o, why, Fault::OtherFormat, Printf("index.bin was made by a newer GameAnimsHelper.exe (its decoder %u, this one's %u)",
        h.DecoderVersion, gaf::DecoderVersion));
    if (fileSize > IndexCap)
      return Refuse(o, why, Fault::TooBig, Printf("index.bin is %llu bytes, over the 64 MB a list can be",
        static_cast<unsigned long long>(fileSize)));
    if (h.FileBytes < sizeof(IndexHeader))
      return Refuse(o, why, Fault::Damaged, TextIndexNotOurs, Printf("its FileBytes %u is under its header's 128", h.FileBytes));
    if (h.FileBytes > fileSize)
      return Refuse(o, why, Fault::CutShort, TextIndexShort, Printf("%llu bytes of its %u",
        static_cast<unsigned long long>(fileSize), h.FileBytes));
    if (h.FileBytes < fileSize)
      return Refuse(o, why, Fault::SizeMismatch, Printf("index.bin is %llu bytes, not the %u its header says",
        static_cast<unsigned long long>(fileSize), h.FileBytes));
    return true;
  }

  // The whole of index.bin, after CheckIndexHead: its body CRC, then that every part lies where it may.
  bool CheckIndexBody(uint8_t const* p, uint64_t size, std::string& why, Outcome& o)
  {
    IndexHeader h;
    std::memcpy(&h, p, sizeof h);
    if (gaf::Crc32(p + sizeof h, static_cast<size_t>(size - sizeof h)) != h.BodyCrc)
      return Refuse(o, why, Fault::CheckFailed, TextIndexCheck, "its body's CRC");

    auto bad = [&](std::string const& detail) { return Refuse(o, why, Fault::Damaged, TextIndexNotOurs, detail); };

    struct Section
    {
      char const* Name;
      uint64_t Offset, Bytes;
    };
    Section s[6] = {
      { "strings", h.StringsOffset, h.StringsBytes },
      { "names", h.NamesOffset, 4ull * h.NamesCount },
      { "banks", h.BanksOffset, sizeof(BankRec) * static_cast<uint64_t>(h.BanksCount) },
      { "stamps", h.StampsOffset, sizeof(StampRec) * static_cast<uint64_t>(h.StampsCount) },
      { "rows", h.RowsOffset, sizeof(RowRec) * static_cast<uint64_t>(h.RowsCount) },
      { "lists", h.ListsOffset, 2ull * h.ListsCount },
    };
    for (Section const& x : s)
    {
      if (x.Offset % 16)
        return bad(Printf("its %s at %llu aren't 16-aligned", x.Name, static_cast<unsigned long long>(x.Offset)));
      if (x.Offset < sizeof(IndexHeader))
        return bad(Printf("its %s at %llu are inside its header", x.Name, static_cast<unsigned long long>(x.Offset)));
      if (x.Offset > size || x.Bytes > size - x.Offset)
        return bad(Printf("its %s (%llu bytes at %llu) run past its %llu bytes", x.Name, static_cast<unsigned long long>(x.Bytes),
          static_cast<unsigned long long>(x.Offset), static_cast<unsigned long long>(size)));
    }
    {
      Section sorted[6];
      std::copy(s, s + 6, sorted);
      std::sort(sorted, sorted + 6, [](Section const& a, Section const& b) { return a.Offset < b.Offset; });
      uint64_t end = sizeof(IndexHeader);
      char const* last = "header";
      for (Section const& x : sorted)
      {
        if (!x.Bytes)
          continue;
        if (x.Offset < end)
          return bad(Printf("its %s and %s overlap", last, x.Name));
        end = x.Offset + x.Bytes;
        last = x.Name;
      }
    }

    char const* strings = reinterpret_cast<char const*>(p + h.StringsOffset);
    const uint32_t stringBytes = h.StringsBytes;
    if (stringBytes && strings[stringBytes - 1] != '\0')
      return bad("its strings don't end with a 0");
    // No string over PathCap bytes; those over StringCap noted, for the check after the stamps (every string lies
    // between two 0s or the section's start: each run looked at)
    std::vector<uint32_t> longRuns;   // their starts, rising
    for (uint32_t at = 0, from = 0; at < stringBytes; ++at)
      if (strings[at] == '\0')
      {
        if (at - from > game_anims_cache::PathCap)
          return bad(Printf("its string at %u is %u bytes, over the %u a path may be", from, at - from,
            game_anims_cache::PathCap));
        if (at - from > game_anims_cache::StringCap)
          longRuns.push_back(from);
        from = at + 1;
      }
    // NoString, or the start of a string inside Strings (which ends with a 0, so every string there is terminated).
    auto strOk = [&](uint32_t at) { return at == gaf::NoString || (at < stringBytes && (at == 0 || strings[at - 1] == '\0')); };

    if (!strOk(h.DataRoot) || !strOk(h.ToolsVersion))
      return bad("its header's DataRoot or ToolsVersion isn't a string of its own");

    if (h.NamesCount > gaf::NameUnnamed)
      return bad(Printf("its %u names are over the %u a list entry can name", h.NamesCount, static_cast<unsigned>(gaf::NameUnnamed)));
    char const* previous = nullptr;
    for (uint32_t i = 0; i < h.NamesCount; ++i)
    {
      const uint32_t at = At<uint32_t>(p, h.NamesOffset + 4ull * i);
      if (at == gaf::NoString || !strOk(at))
        return bad(Printf("its name %u isn't a string of its own", i));
      char const* name = strings + at;
      if (previous && std::strcmp(previous, name) >= 0)
        return bad(Printf("its names aren't sorted (at %u)", i));
      previous = name;
    }

    if (h.BanksCount > 0xFFFFu)
      return bad(Printf("its %u banks are over the 65535 a row can name", h.BanksCount));
    for (uint32_t i = 0; i < h.BanksCount; ++i)
    {
      const BankRec b = At<BankRec>(p, h.BanksOffset + sizeof(BankRec) * static_cast<uint64_t>(i));
      if (!strOk(b.Name) || !strOk(b.Bundle) || !strOk(b.Why))
        return bad(Printf("its bank %u's strings aren't its own", i));
      if (b.Side > 1 || b.Status > 3 || b.FailKind > 7)
        return bad(Printf("its bank %u has side %u, status %u, fail kind %u", i, b.Side, b.Status, b.FailKind));
    }

    for (uint32_t i = 0; i < h.StampsCount; ++i)
    {
      const StampRec t = At<StampRec>(p, h.StampsOffset + sizeof(StampRec) * static_cast<uint64_t>(i));
      if (!strOk(t.Path))
        return bad(Printf("its stamp %u's path isn't a string of its own", i));
    }

    for (uint32_t i = 0; i < h.RowsCount; ++i)
    {
      const RowRec r = At<RowRec>(p, h.RowsOffset + sizeof(RowRec) * static_cast<uint64_t>(i));
      if (!strOk(r.Name) || !strOk(r.Controller) || !strOk(r.Target) || !strOk(r.Why))
        return bad(Printf("its row %u's strings aren't its own", i));
      if (r.Bank >= h.BanksCount)
        return bad(Printf("its row %u's bank %u is past its %u banks", i, r.Bank, h.BanksCount));
      if (r.AnimBank != 0xFFFFu && r.AnimBank >= h.BanksCount)
        return bad(Printf("its row %u's anim bank %u is past its %u banks", i, r.AnimBank, h.BanksCount));
      if (r.Status > gaf::StatusEmpty)
        return bad(Printf("its row %u's status is %u", i, r.Status));
      if (static_cast<uint64_t>(r.ListStart) + r.ListCount > h.ListsCount)
        return bad(Printf("its row %u's list (%u at %u) runs past its %u list entries", i, r.ListCount, r.ListStart, h.ListsCount));
      if (r.DataBytes)
      {
        const uint64_t minimum = gaf::BlobBytes(0, 0, 0, 0);
        if (r.DataOffset % 16 || r.DataOffset < sizeof(ClipsHeader) || r.DataBytes < minimum ||
            r.DataOffset > h.ClipsBytes || r.DataBytes > h.ClipsBytes - r.DataOffset)
          return bad(Printf("its row %u's data (%u bytes at %llu) isn't inside clips.bin's %llu", i, r.DataBytes,
            static_cast<unsigned long long>(r.DataOffset), static_cast<unsigned long long>(h.ClipsBytes)));
      }
    }

    for (uint32_t i = 0; i < h.ListsCount; ++i)
    {
      const uint16_t e = At<uint16_t>(p, h.ListsOffset + 2ull * i);
      const uint16_t name = e & gaf::NameMask;
      if (name != gaf::NameUnnamed && name >= h.NamesCount)
        return bad(Printf("its list entry %u names joint %u, past its %u names", i, name, h.NamesCount));
      if ((e & gaf::RoleMask) == gaf::RoleMask)
        return bad(Printf("its list entry %u has role bits 3", i));
    }

    // A string over StringCap: only a path (the DataRoot, a stamp's Path), and named by nothing else (a name, a bank's
    // or a row's string, ToolsVersion: what the Pose window's list shows)
    if (!longRuns.empty())
    {
      // (the paths' offsets read once, sorted, each long run looked up in them: not every stamp read for each one, review
      // FINAL 3)
      std::vector<uint32_t> paths;
      paths.reserve(static_cast<size_t>(h.StampsCount) + 1);
      paths.push_back(h.DataRoot);
      for (uint32_t i = 0; i < h.StampsCount; ++i)
        paths.push_back(At<StampRec>(p, h.StampsOffset + sizeof(StampRec) * static_cast<uint64_t>(i)).Path);
      std::sort(paths.begin(), paths.end());
      for (uint32_t from : longRuns)
      {
        const bool path = std::binary_search(paths.begin(), paths.end(), from);
        if (!path)
          return bad(Printf("its string at %u is %u bytes, over the %u a string may be", from,
            static_cast<unsigned>(std::strlen(strings + from)), game_anims_cache::StringCap));
      }
      auto isLong = [&](uint32_t at) {
        return at != gaf::NoString && std::binary_search(longRuns.begin(), longRuns.end(), at);
      };
      auto named = [&](char const* what, uint32_t i, uint32_t at) {
        return bad(Printf("its %s %u names the path at %u (%u bytes, over the %u a string may be)", what, i, at,
          static_cast<unsigned>(std::strlen(strings + at)), game_anims_cache::StringCap));
      };
      if (isLong(h.ToolsVersion))
        return named("ToolsVersion", 0, h.ToolsVersion);
      for (uint32_t i = 0; i < h.NamesCount; ++i)
      {
        const uint32_t at = At<uint32_t>(p, h.NamesOffset + 4ull * i);
        if (isLong(at))
          return named("name", i, at);
      }
      for (uint32_t i = 0; i < h.BanksCount; ++i)
      {
        const BankRec b = At<BankRec>(p, h.BanksOffset + sizeof(BankRec) * static_cast<uint64_t>(i));
        for (uint32_t at : { b.Name, b.Bundle, b.Why })
          if (isLong(at))
            return named("bank", i, at);
      }
      for (uint32_t i = 0; i < h.RowsCount; ++i)
      {
        const RowRec r = At<RowRec>(p, h.RowsOffset + sizeof(RowRec) * static_cast<uint64_t>(i));
        for (uint32_t at : { r.Name, r.Controller, r.Target, r.Why })
          if (isLong(at))
            return named("row", i, at);
      }
    }
    return true;
  }

  // clips.bin opened and its header checked. List: the texts of U20 (the index loader); Blob: those of U52 (one clip).
  enum class Context
  {
    List,
    Blob
  };

  bool OpenClips(std::wstring const& path, Context ctx, Handle& f, ClipsHeader& h, uint64_t& size, std::string& why, Outcome& o)
  {
    const bool list = ctx == Context::List;
    f.H = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (!f.Ok())
    {
      const DWORD e = GetLastError();
      const Fault code = IsMissing(e) ? Fault::Missing : Fault::OpenFailed;
      if (list && code == Fault::Missing)
        return Refuse(o, why, code, TextClipsMissing);
      return Refuse(o, why, code, Printf("clips.bin couldn't be opened (error %lu)", e));
    }
    DWORD err = 0;
    if (!SizeOf(f.H, size, err))
      return Refuse(o, why, Fault::Io, Printf("clips.bin couldn't be read (error %lu)", err));
    uint8_t head[sizeof(ClipsHeader)] = {};
    uint64_t got = 0;
    if (!ReadUpTo(f.H, head, sizeof head, got, err))
      return Refuse(o, why, Fault::Io, Printf("clips.bin couldn't be read (error %lu)", err));
    if (got < sizeof head)
      return Refuse(o, why, Fault::CutShort, list ? "clips.bin is cut short" : "clips.bin is cut short: Read them again",
        Printf("%llu bytes, under its header's 64", static_cast<unsigned long long>(size)));
    std::memcpy(&h, head, sizeof h);
    if (std::memcmp(h.Magic, ClipsMagic, sizeof ClipsMagic) != 0)
      return Refuse(o, why, Fault::NotOurs, list ? "clips.bin isn't a clips file of the tools'" :
        "clips.bin isn't a clips file of the tools': Read them again", "its magic");
    if (h.FormatVersion != gaf::FormatVersion)
      return Refuse(o, why, Fault::OtherFormat, list ? Printf("clips.bin was made by another version of the tools (its format %u, this one reads %u)",
        h.FormatVersion, gaf::FormatVersion) : std::string(TextBlobOtherReading), Printf("its format %u", h.FormatVersion));
    if (gaf::Crc32(head, offsetof(ClipsHeader, HeaderCrc)) != h.HeaderCrc)
      return Refuse(o, why, Fault::CheckFailed, list ? "clips.bin: its check doesn't match" : TextBlobDamaged, "its header's CRC");
    if (h.DecoderVersion > gaf::DecoderVersion)
      return Refuse(o, why, Fault::OtherFormat, list ? Printf("clips.bin was made by a newer GameAnimsHelper.exe (its decoder %u, this one's %u)",
        h.DecoderVersion, gaf::DecoderVersion) : std::string(TextBlobOtherReading), Printf("its decoder %u", h.DecoderVersion));
    return true;
  }

  // A blob read whole (its CRC already checked): its own header and channel table against the row.
  // 0: fine; 1: it doesn't add up; 2: it isn't this row's clip.
  int CheckBlob(uint8_t const* p, uint32_t bytes, RowRec const& row, std::string& detail)
  {
    BlobHeader b;
    std::memcpy(&b, p, sizeof b);
    if (b.Magic != gaf::BlobMagic)
    {
      detail = Printf("its magic is 0x%08X", b.Magic);
      return 1;
    }
    if (b.AnimSerial != row.AnimSerial || b.Keys != row.Keys)
    {
      detail = Printf("its serial %u and %u keys, the list's %u and %u", b.AnimSerial, b.Keys, row.AnimSerial, row.Keys);
      return 2;
    }
    if (b.Keys == 0 || b.MovingQuats > b.Quats || b.MovingVecs > b.Vecs)
    {
      detail = Printf("%u keys, %u of %u quats and %u of %u vec3s moving", b.Keys, b.MovingQuats, b.Quats, b.MovingVecs, b.Vecs);
      return 1;
    }
    const uint32_t rowFloats = 4u * b.MovingQuats + 3u * b.MovingVecs;
    const uint32_t constFloats = 4u * (b.Quats - b.MovingQuats) + 3u * (b.Vecs - b.MovingVecs);
    if (b.RowFloats != rowFloats || b.ConstFloats != constFloats)
    {
      detail = Printf("its %u row floats and %u constants, not %u and %u", b.RowFloats, b.ConstFloats, rowFloats, constFloats);
      return 1;
    }
    const uint32_t channels = static_cast<uint32_t>(b.Quats) + b.Vecs;
    if (channels != row.ListCount)
    {
      detail = Printf("its %u channels, the list's %u", channels, row.ListCount);
      return 1;
    }
    const uint64_t want = gaf::BlobBytes(b.Keys, channels, constFloats, rowFloats);
    if (want != bytes)
    {
      detail = Printf("its counts make %llu bytes, not its %u", static_cast<unsigned long long>(want), bytes);
      return 1;
    }
    uint32_t movingQuats = 0, movingVecs = 0;
    for (uint32_t c = 0; c < channels; ++c)
    {
      BlobChannel ch;
      std::memcpy(&ch, p + sizeof(BlobHeader) + sizeof(BlobChannel) * static_cast<size_t>(c), sizeof ch);
      const uint8_t kind = c < b.Quats ? 0 : 1;
      const uint32_t width = kind ? 3u : 4u;
      const uint32_t room = ch.Moving ? rowFloats : constFloats;
      if (ch.Kind != kind || ch.Moving > 1 || ch.Offset > room || width > room - ch.Offset)
      {
        detail = Printf("its channel %u (kind %u, moving %u, at %u)", c, ch.Kind, ch.Moving, ch.Offset);
        return 1;
      }
      if (ch.Moving)
        ++(kind ? movingVecs : movingQuats);
    }
    if (movingQuats != b.MovingQuats || movingVecs != b.MovingVecs)
    {
      detail = Printf("its channels have %u and %u moving, its header %u and %u", movingQuats, movingVecs, b.MovingQuats, b.MovingVecs);
      return 1;
    }
    return 0;
  }

  bool ByteLess(std::string const& a, std::string const& b)
  {
    const size_t n = a.size() < b.size() ? a.size() : b.size();
    const int c = n ? std::memcmp(a.data(), b.data(), n) : 0;
    return c < 0 || (c == 0 && a.size() < b.size());
  }

  const IndexHeader g_NoHeader = {};
  const RowRec g_NoRow = {};
  const BankRec g_NoBank = {};
  const StampRec g_NoStamp = {};
}

namespace game_anims_cache
{
  // ----------------------------------------------------------------------------------------------------------------
  // ClipsWriter
  // ----------------------------------------------------------------------------------------------------------------
  ClipsWriter::ClipsWriter()
    : m_File(nullptr), m_Used(0), m_At(0), m_BuildId(0), m_Blobs(0), m_Broken(false), m_Fault(Fault::None)
  {
  }

  ClipsWriter::~ClipsWriter()
  {
    if (m_File)
      CloseHandle(static_cast<HANDLE>(m_File));
  }

  bool ClipsWriter::Fail(Fault f, std::string const& text, std::string& why)
  {
    m_Fault = f;
    why = text;
    return false;
  }

  bool ClipsWriter::Open(std::wstring const& tmp, uint64_t buildId, std::string& why)
  {
    try
    {
      m_Fault = Fault::None;
      if (m_File)
        return Fail(Fault::Refused, m_FileName + " is open already", why);
      // Abandon deletes only the file this Open made: not one it couldn't open (another program's), nor an earlier one.
      m_Path.clear();
      std::wstring path = tmp;
      m_FileName = LeafName(tmp);
      m_Buf.resize(WriteBuffer);
      HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
      if (h == INVALID_HANDLE_VALUE)
        return Fail(Fault::OpenFailed, Printf("%s couldn't be made (error %lu)", m_FileName.c_str(), GetLastError()), why);
      m_File = h;
      m_Path.swap(path);
      m_Used = 0;
      m_At = 0;
      m_BuildId = buildId;
      m_Blobs = 0;
      m_Broken = false;
      m_BrokenWhy.clear();
      const uint8_t zero[sizeof(ClipsHeader)] = {};
      return Put(zero, sizeof zero, why);   // the header's place; it is written at Close
    }
    catch (std::bad_alloc const&)
    {
      m_Fault = Fault::Memory;
      why = TextMemory;
      return false;
    }
    catch (...)
    {
      m_Fault = Fault::Internal;
      why = TextInternal;
      return false;
    }
  }

  bool ClipsWriter::Flush(std::string& why)
  {
    if (!m_Used)
      return true;
    DWORD err = 0;
    if (!WriteAll(static_cast<HANDLE>(m_File), m_Buf.data(), m_Used, err))
    {
      m_Broken = true;
      m_BrokenWhy = Printf("%s couldn't be written (error %lu)", m_FileName.c_str(), err);
      return Fail(Fault::Io, m_BrokenWhy, why);
    }
    m_Used = 0;
    return true;
  }

  bool ClipsWriter::Put(void const* p, size_t n, std::string& why)
  {
    uint8_t const* s = static_cast<uint8_t const*>(p);
    while (n)
    {
      const size_t room = m_Buf.size() - m_Used;
      const size_t k = n < room ? n : room;
      std::memcpy(m_Buf.data() + m_Used, s, k);
      m_Used += k;
      s += k;
      n -= k;
      m_At += k;
      if (m_Used == m_Buf.size() && !Flush(why))
        return false;
    }
    return true;
  }

  bool ClipsWriter::Add(uint32_t serial, uint32_t keys, uint16_t const* keyTimes, uint8_t const* kinds, size_t channels,
    float const* values, uint64_t& offset, uint32_t& bytes, uint32_t& crc, std::vector<uint8_t>& moving, std::string& why)
  {
    try
    {
      m_Fault = Fault::None;
      if (!m_File)
        return Fail(Fault::Refused, "the clips file isn't open", why);
      if (m_Broken)
        return Fail(Fault::Io, m_BrokenWhy, why);
      if (!keys || !keyTimes)
        return Fail(Fault::Refused, Printf("clip %u has no keys", serial), why);
      if (channels && (!kinds || !values))
        return Fail(Fault::Refused, Printf("clip %u has channels but no kinds or values", serial), why);
      if (channels > 0xFFFFu)
        return Fail(Fault::Refused, Printf("clip %u has %llu channels, over 65535", serial, static_cast<unsigned long long>(channels)), why);
      if (m_Blobs == 0xFFFFFFFFu)
        return Fail(Fault::Refused, "the clips file is full (2^32 - 1 clips)", why);
      if (keyTimes[0] != 0)
        return Fail(Fault::Refused, Printf("clip %u's first key is at frame %u, not 0", serial, keyTimes[0]), why);
      for (uint32_t k = 1; k < keys; ++k)
        if (keyTimes[k] <= keyTimes[k - 1])
          return Fail(Fault::Refused, Printf("clip %u's key %u (frame %u) doesn't come after the one before it (frame %u)",
            serial, k, keyTimes[k], keyTimes[k - 1]), why);

      uint32_t quats = 0, vecs = 0;
      for (size_t c = 0; c < channels; ++c)
      {
        if (kinds[c] == 0)
        {
          if (vecs)
            return Fail(Fault::Refused, Printf("clip %u's channel %llu is a quat after a vec3 (quats come first)", serial,
              static_cast<unsigned long long>(c)), why);
          ++quats;
        }
        else if (kinds[c] == 1)
          ++vecs;
        else
          return Fail(Fault::Refused, Printf("clip %u's channel %llu has kind %u", serial, static_cast<unsigned long long>(c), kinds[c]), why);
      }

      // Constants: every key bit-equal to key 0 (so -0.0 isn't 0.0, and NaNs are equal only with the same payload).
      moving.assign(channels, 0);
      uint32_t movingQuats = 0, movingVecs = 0;
      size_t at = 0;
      for (size_t c = 0; c < channels; ++c)
      {
        const size_t width = kinds[c] ? 3 : 4;
        uint8_t const* ch = reinterpret_cast<uint8_t const*>(values + at);
        for (uint32_t k = 1; k < keys; ++k)
          if (std::memcmp(ch + 4 * width * k, ch, 4 * width) != 0)
          {
            moving[c] = 1;
            ++(kinds[c] ? movingVecs : movingQuats);
            break;
          }
        at += static_cast<size_t>(keys) * width;
      }

      const uint32_t rowFloats = 4u * movingQuats + 3u * movingVecs;
      const uint32_t constFloats = 4u * (quats - movingQuats) + 3u * (vecs - movingVecs);
      const uint64_t total = gaf::BlobBytes(keys, static_cast<uint32_t>(channels), constFloats, rowFloats);
      if (total > 0xFFFFFFFFull)
        return Fail(Fault::Refused, Printf("clip %u would be %llu bytes, over 4 GB", serial, static_cast<unsigned long long>(total)), why);

      m_Blob.assign(static_cast<size_t>(total), 0);
      uint8_t* b = m_Blob.data();
      BlobHeader h = {};
      h.Magic = gaf::BlobMagic;
      h.AnimSerial = serial;
      h.Keys = keys;
      h.Quats = static_cast<uint16_t>(quats);
      h.Vecs = static_cast<uint16_t>(vecs);
      h.MovingQuats = static_cast<uint16_t>(movingQuats);
      h.MovingVecs = static_cast<uint16_t>(movingVecs);
      h.RowFloats = rowFloats;
      h.ConstFloats = constFloats;
      std::memcpy(b, &h, sizeof h);
      uint8_t* table = b + sizeof h;
      uint8_t* times = table + sizeof(BlobChannel) * channels;
      uint8_t* consts = times + 4 * ((static_cast<size_t>(keys) + 1) / 2);
      uint8_t* rows = consts + 4 * static_cast<size_t>(constFloats);
      std::memcpy(times, keyTimes, 2 * static_cast<size_t>(keys));

      uint32_t column = 0, constAt = 0;
      at = 0;
      for (size_t c = 0; c < channels; ++c)
      {
        const uint32_t width = kinds[c] ? 3u : 4u;
        uint8_t const* ch = reinterpret_cast<uint8_t const*>(values + at);
        BlobChannel bc = {};
        bc.Kind = kinds[c];
        bc.Moving = moving[c];
        if (moving[c])
        {
          bc.Offset = column;
          for (uint32_t k = 0; k < keys; ++k)
            std::memcpy(rows + 4 * (static_cast<size_t>(k) * rowFloats + column), ch + 4 * static_cast<size_t>(width) * k, 4 * width);
          column += width;
        }
        else
        {
          bc.Offset = constAt;
          std::memcpy(consts + 4 * static_cast<size_t>(constAt), ch, 4 * width);
          constAt += width;
        }
        std::memcpy(table + sizeof(BlobChannel) * c, &bc, sizeof bc);
        at += static_cast<size_t>(keys) * width;
      }
      const uint32_t sum = gaf::Crc32(b, static_cast<size_t>(total) - 4);
      std::memcpy(b + total - 4, &sum, 4);

      const uint64_t where = m_At;
      if (!Put(b, static_cast<size_t>(total), why))
        return false;
      const uint8_t zero[16] = {};
      const size_t pad = static_cast<size_t>((16 - (m_At & 15)) & 15);
      if (pad && !Put(zero, pad, why))
        return false;
      ++m_Blobs;
      offset = where;
      bytes = static_cast<uint32_t>(total);
      crc = sum;
      return true;
    }
    catch (std::bad_alloc const&)
    {
      m_Fault = Fault::Memory;
      why = TextMemory;
      return false;
    }
    catch (...)
    {
      m_Fault = Fault::Internal;
      why = TextInternal;
      return false;
    }
  }

  bool ClipsWriter::Close(uint64_t& fileBytes, std::string& why)
  {
    try
    {
      m_Fault = Fault::None;
      if (!m_File)
        return Fail(Fault::Refused, "the clips file isn't open", why);
      const bool flushed = !m_Broken && Flush(why);   // Flush writes through m_File: before it is handed to f
      Handle f(static_cast<HANDLE>(m_File));
      m_File = nullptr;
      if (m_Broken || !flushed)
        return Fail(Fault::Io, m_BrokenWhy, why);
      ClipsHeader h = {};
      std::memcpy(h.Magic, ClipsMagic, sizeof ClipsMagic);
      h.FormatVersion = gaf::FormatVersion;
      h.DecoderVersion = gaf::DecoderVersion;
      h.BuildId = m_BuildId;
      h.FileBytes = m_At;
      h.Blobs = m_Blobs;
      h.HeaderCrc = gaf::Crc32(&h, offsetof(ClipsHeader, HeaderCrc));
      DWORD err = 0;
      uint64_t size = 0;
      if (!SeekTo(f.H, 0, err) || !WriteAll(f.H, &h, sizeof h, err) || !SizeOf(f.H, size, err))
      {
        m_Broken = true;
        m_BrokenWhy = Printf("%s couldn't be written (error %lu)", m_FileName.c_str(), err);
        return Fail(Fault::Io, m_BrokenWhy, why);
      }
      if (size != m_At)
      {
        m_Broken = true;
        m_BrokenWhy = Printf("%s is %llu bytes, not the %llu written", m_FileName.c_str(), static_cast<unsigned long long>(size),
          static_cast<unsigned long long>(m_At));
        return Fail(Fault::Io, m_BrokenWhy, why);
      }
      if (!f.Close())
      {
        m_Broken = true;
        m_BrokenWhy = Printf("%s couldn't be closed (error %lu)", m_FileName.c_str(), GetLastError());
        return Fail(Fault::Io, m_BrokenWhy, why);
      }
      fileBytes = m_At;
      return true;
    }
    catch (std::bad_alloc const&)
    {
      m_Fault = Fault::Memory;
      why = TextMemory;
      return false;
    }
    catch (...)
    {
      m_Fault = Fault::Internal;
      why = TextInternal;
      return false;
    }
  }

  void ClipsWriter::Abandon()
  {
    if (m_File)
      CloseHandle(static_cast<HANDLE>(m_File));
    m_File = nullptr;
    if (!m_Path.empty())
      DeleteFileW(m_Path.c_str());
  }

  // ----------------------------------------------------------------------------------------------------------------
  // IndexWriter
  // ----------------------------------------------------------------------------------------------------------------
  struct IndexWriter::Lookup
  {
    std::unordered_map<std::string, uint32_t> StringAt;
    std::unordered_map<std::string, uint16_t> NameId;
    // The strings String stored cut to StringCap, by their whole texts (to PathCap): their cut copy's offset, so one given
    // again is stored once (review FINAL 3; build 8C30 stored such a string once too). Whole: the same texts by those
    // offsets, for Write (the header's DataRoot and the stamps' paths are written whole); each points at its LongAt key
    // (an unordered_map's node never moves). IndexCap bytes of whole texts at most, the oldest let go first, from both
    // (one given again after that is stored again; the helper gives a list's paths last: its stamps, then its DataRoot,
    // just before Write)
    std::unordered_map<std::string, uint32_t> LongAt;
    std::unordered_map<uint32_t, std::string const*> Whole;
    std::deque<uint32_t> WholeOrder;
    size_t WholeBytes = 0;
  };

  IndexWriter::IndexWriter() = default;
  IndexWriter::~IndexWriter() = default;

  void IndexWriter::Broke(Fault f, char const* text)
  {
    if (m_Fault != Fault::None)
      return;
    m_Fault = f;
    try
    {
      m_Why = text;
    }
    catch (...)
    {
      m_Why.clear();   // Write then says "out of memory"
    }
  }

  uint32_t IndexWriter::String(std::string const& s)
  {
    try
    {
      if (!m_Lookup)
        m_Lookup.reset(new Lookup());
      Lookup& k = *m_Lookup;
      // (over StringCap: stored cut to StringCap, looked up by its whole text, cut only past PathCap, apart from the
      // shorter strings (a short string the same as its cut copy is another string: Write may write a path's whole text
      // for its offset); its whole text kept for Write, which writes it whole for the DataRoot and a stamp's Path that
      // name it, the cut copy staying for any other field)
      std::string whole, cut;
      std::string const& v = CutString(s, whole, PathCap);
      const bool longer = v.size() > StringCap;
      std::string const& stored = longer ? CutString(v, cut, StringCap) : v;
      if (!longer)
      {
        auto it = k.StringAt.find(v);
        if (it != k.StringAt.end())
          return it->second;
      }
      else
      {
        auto it = k.LongAt.find(v);
        if (it != k.LongAt.end())
          return it->second;
      }
      if (v.find('\0') != std::string::npos)
      {
        Broke(Fault::Refused, "a string with a 0 byte inside it");
        return gaf::NoString;
      }
      if (m_Strings.size() + stored.size() + 1 > IndexCap)
      {
        Broke(Fault::Refused, "its strings are over 64 MB");
        return gaf::NoString;
      }
      const uint32_t at = static_cast<uint32_t>(m_Strings.size());
      m_Strings.insert(m_Strings.end(), stored.begin(), stored.end());
      m_Strings.push_back('\0');
      if (!longer)
        k.StringAt.emplace(v, at);
      else
      {
        auto made = k.LongAt.emplace(v, at);
        k.Whole.emplace(at, &made.first->first);
        k.WholeOrder.push_back(at);
        k.WholeBytes += v.size();
        while (k.WholeBytes > IndexCap && !k.WholeOrder.empty())
        {
          auto oldest = k.Whole.find(k.WholeOrder.front());
          if (oldest != k.Whole.end())
          {
            k.WholeBytes -= oldest->second->size();
            auto key = k.LongAt.find(*oldest->second);   // (found before either is erased: the pointer is that key's)
            k.Whole.erase(oldest);
            if (key != k.LongAt.end())
              k.LongAt.erase(key);
          }
          k.WholeOrder.pop_front();
        }
      }
      return at;
    }
    catch (std::bad_alloc const&)
    {
      Broke(Fault::Memory, TextMemory);
    }
    catch (...)
    {
      Broke(Fault::Internal, TextInternal);
    }
    return gaf::NoString;
  }

  uint16_t IndexWriter::Name(std::string const& joint)
  {
    try
    {
      if (!m_Lookup)
        m_Lookup.reset(new Lookup());
      // (cut to StringCap before the lookup: two names alike in their first StringCap bytes are one name, so the sorted
      // names stay distinct)
      std::string cut;
      std::string const& key = CutString(joint, cut, StringCap);
      auto it = m_Lookup->NameId.find(key);
      if (it != m_Lookup->NameId.end())
        return it->second;
      if (m_Names.size() >= gaf::NameUnnamed)
      {
        Broke(Fault::Refused, "over 16383 joint names");
        return gaf::NameUnnamed;
      }
      const uint32_t at = String(key);
      if (at == gaf::NoString)
        return gaf::NameUnnamed;
      const uint16_t id = static_cast<uint16_t>(m_Names.size());
      m_Names.push_back(key);
      m_NameString.push_back(at);
      m_Lookup->NameId.emplace(key, id);
      return id;
    }
    catch (std::bad_alloc const&)
    {
      Broke(Fault::Memory, TextMemory);
    }
    catch (...)
    {
      Broke(Fault::Internal, TextInternal);
    }
    return gaf::NameUnnamed;
  }

  uint32_t IndexWriter::List(std::vector<uint16_t> const& entries)
  {
    try
    {
      if (m_Lists.size() + entries.size() > IndexCap / 2)
      {
        Broke(Fault::Refused, "its lists are over 64 MB");
        return 0;
      }
      const uint32_t at = static_cast<uint32_t>(m_Lists.size());
      m_Lists.insert(m_Lists.end(), entries.begin(), entries.end());
      return at;
    }
    catch (std::bad_alloc const&)
    {
      Broke(Fault::Memory, TextMemory);
    }
    catch (...)
    {
      Broke(Fault::Internal, TextInternal);
    }
    return 0;
  }

  void IndexWriter::Bank(BankRec const& b)
  {
    try
    {
      m_Banks.push_back(b);
    }
    catch (std::bad_alloc const&)
    {
      Broke(Fault::Memory, TextMemory);
    }
    catch (...)
    {
      Broke(Fault::Internal, TextInternal);
    }
  }

  void IndexWriter::Stamp(std::string const& path, uint64_t size, uint64_t lastWrite)
  {
    StampRec t = {};
    t.Path = String(path);
    t.Size = size;
    t.LastWrite = lastWrite;
    try
    {
      m_Stamps.push_back(t);
    }
    catch (std::bad_alloc const&)
    {
      Broke(Fault::Memory, TextMemory);
    }
    catch (...)
    {
      Broke(Fault::Internal, TextInternal);
    }
  }

  void IndexWriter::Row(RowRec const& r)
  {
    try
    {
      m_Rows.push_back(r);
    }
    catch (std::bad_alloc const&)
    {
      Broke(Fault::Memory, TextMemory);
    }
    catch (...)
    {
      Broke(Fault::Internal, TextInternal);
    }
  }

  bool IndexWriter::Write(std::wstring const& tmp, IndexHeader const& base, std::string& why)
  {
    Outcome o;
    return Write(tmp, base, why, o);
  }

  bool IndexWriter::Write(std::wstring const& tmp, IndexHeader const& base, std::string& why, Outcome& o)
  {
    o.Code = Fault::None;
    o.Detail.clear();
    try
    {
      if (m_Fault != Fault::None)
        return Refuse(o, why, m_Fault, m_Why.empty() ? std::string(TextMemory) : m_Why);
      if (base.DecoderVersion > gaf::DecoderVersion)
        return Refuse(o, why, Fault::Refused, Printf("its decoder version %u is newer than this code's %u", base.DecoderVersion,
          gaf::DecoderVersion));
      if (m_Names.size() != m_NameString.size())
        return Refuse(o, why, Fault::Internal, TextInternal);
      const std::string file = LeafName(tmp);

      // The names sorted by their bytes; remap[provisional id] = final id.
      const size_t names = m_Names.size();
      std::vector<uint16_t> order(names), remap(names);
      for (size_t i = 0; i < names; ++i)
        order[i] = static_cast<uint16_t>(i);
      std::sort(order.begin(), order.end(), [this](uint16_t a, uint16_t b) { return ByteLess(m_Names[a], m_Names[b]); });
      for (size_t r = 0; r < names; ++r)
        remap[order[r]] = static_cast<uint16_t>(r);

      // The paths String cut to StringCap (the header's DataRoot, each stamp's Path, with their whole texts kept): each
      // written whole after the other strings, and only that field pointed there (the cut copy stays where it was for
      // any other field naming it). Every other string is as String stored it, StringCap bytes at most.
      IndexHeader h = base;
      std::vector<StampRec> stamps(m_Stamps);
      std::vector<std::pair<uint32_t, std::string const*>> wholePaths;   // (its offset in the strings, its text)
      std::unordered_map<uint32_t, uint32_t> placed;   // (a cut copy's offset: its whole copy's; written once for every
                                                       // path field naming it, review FINAL 3)
      uint64_t stringBytes = m_Strings.size();
      auto putWhole = [&](uint32_t& field) {
        if (!m_Lookup || field == gaf::NoString || stringBytes > IndexCap)   // (over IndexCap: refused below, for its size)
          return;
        auto done = placed.find(field);
        if (done != placed.end())
        {
          field = done->second;
          return;
        }
        auto it = m_Lookup->Whole.find(field);
        if (it == m_Lookup->Whole.end())
          return;
        const uint32_t at = static_cast<uint32_t>(stringBytes);
        placed.emplace(field, at);
        field = at;
        wholePaths.emplace_back(field, it->second);
        stringBytes += it->second->size() + 1;
      };
      putWhole(h.DataRoot);
      for (StampRec& t : stamps)
        putWhole(t.Path);

      // Sections, each 16-aligned, in this order.
      uint64_t end = sizeof(IndexHeader);
      auto place = [&end](uint64_t bytes) {
        end = (end + 15) & ~15ull;
        const uint64_t at = end;
        end += bytes;
        return at;
      };
      const uint64_t stringsAt = place(stringBytes);
      const uint64_t namesAt = place(4ull * names);
      const uint64_t banksAt = place(sizeof(BankRec) * static_cast<uint64_t>(m_Banks.size()));
      const uint64_t stampsAt = place(sizeof(StampRec) * static_cast<uint64_t>(m_Stamps.size()));
      const uint64_t rowsAt = place(sizeof(RowRec) * static_cast<uint64_t>(m_Rows.size()));
      const uint64_t listsAt = place(2ull * m_Lists.size());
      const uint64_t total = (end + 15) & ~15ull;
      if (total > IndexCap)
        return Refuse(o, why, Fault::Refused, Printf("the list would be %llu bytes, over the 64 MB a list can be",
          static_cast<unsigned long long>(total)));

      std::vector<uint8_t> buf(static_cast<size_t>(total), 0);
      uint8_t* p = buf.data();
      if (!m_Strings.empty())
        std::memcpy(p + stringsAt, m_Strings.data(), m_Strings.size());
      for (auto const& w : wholePaths)
        std::memcpy(p + stringsAt + w.first, w.second->data(), w.second->size());   // (its 0: the buffer's)
      for (size_t r = 0; r < names; ++r)
        std::memcpy(p + namesAt + 4 * r, &m_NameString[order[r]], 4);
      if (!m_Banks.empty())
        std::memcpy(p + banksAt, m_Banks.data(), sizeof(BankRec) * m_Banks.size());
      if (!stamps.empty())
        std::memcpy(p + stampsAt, stamps.data(), sizeof(StampRec) * stamps.size());
      if (!m_Rows.empty())
        std::memcpy(p + rowsAt, m_Rows.data(), sizeof(RowRec) * m_Rows.size());
      for (size_t i = 0; i < m_Lists.size(); ++i)
      {
        uint16_t e = m_Lists[i];
        const uint16_t name = e & gaf::NameMask;
        if (name != gaf::NameUnnamed)
        {
          if (name >= names)
            return Refuse(o, why, Fault::Refused, Printf("its list entry %llu names joint %u, but there are %llu names",
              static_cast<unsigned long long>(i), name, static_cast<unsigned long long>(names)));
          e = static_cast<uint16_t>((e & gaf::RoleMask) | remap[name]);
        }
        std::memcpy(p + listsAt + 2 * i, &e, 2);
      }

      uint32_t playable = 0;
      for (RowRec const& r : m_Rows)
        if (r.Status == gaf::StatusPlayable)
          ++playable;

      std::memcpy(h.Magic, IndexMagic, sizeof IndexMagic);
      h.FormatVersion = gaf::FormatVersion;
      h.FileBytes = static_cast<uint32_t>(total);
      h.StringsOffset = static_cast<uint32_t>(stringsAt);
      h.StringsBytes = static_cast<uint32_t>(stringBytes);
      h.NamesOffset = static_cast<uint32_t>(namesAt);
      h.NamesCount = static_cast<uint32_t>(names);
      h.BanksOffset = static_cast<uint32_t>(banksAt);
      h.BanksCount = static_cast<uint32_t>(m_Banks.size());
      h.StampsOffset = static_cast<uint32_t>(stampsAt);
      h.StampsCount = static_cast<uint32_t>(m_Stamps.size());
      h.RowsOffset = static_cast<uint32_t>(rowsAt);
      h.RowsCount = static_cast<uint32_t>(m_Rows.size());
      h.ListsOffset = static_cast<uint32_t>(listsAt);
      h.ListsCount = static_cast<uint32_t>(m_Lists.size());
      h.PlayableRows = playable;
      h.BodyCrc = gaf::Crc32(p + sizeof h, static_cast<size_t>(total - sizeof h));
      h.HeaderCrc = 0;
      std::memcpy(p, &h, sizeof h);
      h.HeaderCrc = gaf::Crc32(p, offsetof(IndexHeader, HeaderCrc));
      std::memcpy(p, &h, sizeof h);

      // The reader's own checks, so a list that is written is a list that loads.
      {
        std::string selfWhy;
        Outcome self;
        if (!CheckIndexHead(p, total, total, selfWhy, self) || !CheckIndexBody(p, total, selfWhy, self))
          return Refuse(o, why, Fault::Refused, Printf("the list doesn't pass its own checks (%s)",
            self.Detail.empty() ? selfWhy.c_str() : self.Detail.c_str()));
      }

      Handle f(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
      if (!f.Ok())
        return Refuse(o, why, Fault::OpenFailed, Printf("%s couldn't be made (error %lu)", file.c_str(), GetLastError()));
      DWORD err = 0;
      if (!WriteAll(f.H, p, total, err))
      {
        f.Close();
        DeleteFileW(tmp.c_str());
        return Refuse(o, why, Fault::Io, Printf("%s couldn't be written (error %lu)", file.c_str(), err));
      }
      if (!f.Close())
      {
        const DWORD e = GetLastError();
        DeleteFileW(tmp.c_str());
        return Refuse(o, why, Fault::Io, Printf("%s couldn't be closed (error %lu)", file.c_str(), e));
      }
      return true;
    }
    catch (std::bad_alloc const&)
    {
      return CaughtMemory(o, why);
    }
    catch (...)
    {
      return CaughtOther(o, why);
    }
  }

  // ----------------------------------------------------------------------------------------------------------------
  // Index
  // ----------------------------------------------------------------------------------------------------------------
  bool Index::Load(std::wstring const& path, std::string& why)
  {
    Outcome o;
    return Load(path, why, o);
  }

  bool Index::Load(std::wstring const& path, std::string& why, Outcome& o)
  {
    o.Code = Fault::None;
    o.Detail.clear();
    std::vector<char>().swap(m_Bytes);
    try
    {
      Handle f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
      if (!f.Ok())
      {
        const DWORD e = GetLastError();
        if (IsMissing(e))
          return Refuse(o, why, Fault::Missing, "index.bin isn't there");
        return Refuse(o, why, Fault::OpenFailed, Printf("index.bin couldn't be opened (error %lu)", e));
      }
      DWORD err = 0;
      uint64_t size = 0, got = 0;
      if (!SizeOf(f.H, size, err))
        return Refuse(o, why, Fault::Io, Printf("index.bin couldn't be read (error %lu)", err));
      uint8_t head[sizeof(IndexHeader)] = {};
      if (!ReadUpTo(f.H, head, size < sizeof head ? size : sizeof head, got, err))
        return Refuse(o, why, Fault::Io, Printf("index.bin couldn't be read (error %lu)", err));
      if (!CheckIndexHead(head, got, size, why, o))
        return false;
      std::vector<char> bytes(static_cast<size_t>(size));
      std::memcpy(bytes.data(), head, sizeof head);
      if (!ReadUpTo(f.H, bytes.data() + sizeof head, size - sizeof head, got, err))
        return Refuse(o, why, Fault::Io, Printf("index.bin couldn't be read (error %lu)", err));
      if (got != size - sizeof head)
        return Refuse(o, why, Fault::CutShort, TextIndexShort, "it got shorter while read");
      if (!CheckIndexBody(reinterpret_cast<uint8_t const*>(bytes.data()), size, why, o))
        return false;
      m_Bytes.swap(bytes);
      return true;
    }
    catch (std::bad_alloc const&)
    {
      std::vector<char>().swap(m_Bytes);
      return CaughtMemory(o, why);
    }
    catch (...)
    {
      std::vector<char>().swap(m_Bytes);
      return CaughtOther(o, why);
    }
  }

  bool Index::OlderDecoder() const
  {
    return Loaded() && Header().DecoderVersion < gaf::DecoderVersion;
  }

  IndexHeader const& Index::Header() const
  {
    if (m_Bytes.size() < sizeof(IndexHeader))
      return g_NoHeader;
    return *reinterpret_cast<IndexHeader const*>(m_Bytes.data());
  }

  uint32_t Index::RowCount() const
  {
    return Loaded() ? Header().RowsCount : 0;
  }

  RowRec const& Index::Row(uint32_t i) const
  {
    if (i >= RowCount())
      return g_NoRow;
    return reinterpret_cast<RowRec const*>(m_Bytes.data() + Header().RowsOffset)[i];
  }

  uint32_t Index::BankCount() const
  {
    return Loaded() ? Header().BanksCount : 0;
  }

  BankRec const& Index::Bank(uint32_t i) const
  {
    if (i >= BankCount())
      return g_NoBank;
    return reinterpret_cast<BankRec const*>(m_Bytes.data() + Header().BanksOffset)[i];
  }

  uint32_t Index::StampCount() const
  {
    return Loaded() ? Header().StampsCount : 0;
  }

  StampRec const& Index::Stamp(uint32_t i) const
  {
    if (i >= StampCount())
      return g_NoStamp;
    return reinterpret_cast<StampRec const*>(m_Bytes.data() + Header().StampsOffset)[i];
  }

  char const* Index::Str(uint32_t offset) const
  {
    if (!Loaded() || offset == gaf::NoString || offset >= Header().StringsBytes)
      return "";
    return m_Bytes.data() + Header().StringsOffset + offset;   // Load checked that Strings ends with a 0
  }

  uint32_t Index::NameCount() const
  {
    return Loaded() ? Header().NamesCount : 0;
  }

  char const* Index::Name(uint16_t id) const
  {
    if (id >= NameCount())
      return "";
    uint32_t at;
    std::memcpy(&at, m_Bytes.data() + Header().NamesOffset + 4ull * id, 4);
    return Str(at);
  }

  uint16_t const* Index::List(RowRec const& r) const
  {
    if (!Loaded() || static_cast<uint64_t>(r.ListStart) + r.ListCount > Header().ListsCount)
      return nullptr;
    return reinterpret_cast<uint16_t const*>(m_Bytes.data() + Header().ListsOffset) + r.ListStart;
  }

  // ----------------------------------------------------------------------------------------------------------------
  // clips.bin
  // ----------------------------------------------------------------------------------------------------------------
  bool ReadClipsHeader(std::wstring const& path, ClipsHeader& out, std::string& why)
  {
    Outcome o;
    return ReadClipsHeader(path, out, why, o);
  }

  bool ReadClipsHeader(std::wstring const& path, ClipsHeader& out, std::string& why, Outcome& o)
  {
    o.Code = Fault::None;
    o.Detail.clear();
    try
    {
      Handle f;
      ClipsHeader h;
      uint64_t size = 0;
      if (!OpenClips(path, Context::List, f, h, size, why, o))
        return false;
      if (size < h.FileBytes)
        return Refuse(o, why, Fault::CutShort, "clips.bin is cut short", Printf("%llu bytes of its %llu",
          static_cast<unsigned long long>(size), static_cast<unsigned long long>(h.FileBytes)));
      if (size > h.FileBytes)
        return Refuse(o, why, Fault::SizeMismatch, Printf("clips.bin is %llu bytes, not the %llu its header says",
          static_cast<unsigned long long>(size), static_cast<unsigned long long>(h.FileBytes)));
      out = h;
      return true;
    }
    catch (std::bad_alloc const&)
    {
      return CaughtMemory(o, why);
    }
    catch (...)
    {
      return CaughtOther(o, why);
    }
  }

  bool CheckClips(std::wstring const& path, IndexHeader const& list, ClipsHeader& out, std::string& why, Outcome& o)
  {
    o.Code = Fault::None;
    o.Detail.clear();
    try
    {
      Handle f;
      ClipsHeader h;
      uint64_t size = 0;
      if (!OpenClips(path, Context::List, f, h, size, why, o))
        return false;
      if (h.BuildId != list.BuildId)
        return Refuse(o, why, Fault::OtherReading, TextClipsOtherReading, Printf("its BuildId %016llX, the list's %016llX",
          static_cast<unsigned long long>(h.BuildId), static_cast<unsigned long long>(list.BuildId)));
      if (h.DecoderVersion != list.DecoderVersion)
        return Refuse(o, why, Fault::OtherReading, TextClipsOtherReading, Printf("its decoder %u, the list's %u",
          h.DecoderVersion, list.DecoderVersion));
      if (size != list.ClipsBytes)
        return Refuse(o, why, Fault::SizeMismatch, Printf("clips.bin is %llu bytes, not the %llu the list says",
          static_cast<unsigned long long>(size), static_cast<unsigned long long>(list.ClipsBytes)));
      if (h.FileBytes != list.ClipsBytes)
        return Refuse(o, why, Fault::SizeMismatch, Printf("clips.bin's header says %llu bytes, not the %llu the list says",
          static_cast<unsigned long long>(h.FileBytes), static_cast<unsigned long long>(list.ClipsBytes)));
      out = h;
      return true;
    }
    catch (std::bad_alloc const&)
    {
      return CaughtMemory(o, why);
    }
    catch (...)
    {
      return CaughtOther(o, why);
    }
  }

  bool ReadBlob(std::wstring const& path, uint64_t buildId, RowRec const& row, std::vector<char>& out, std::string& why)
  {
    Outcome o;
    return ReadBlob(path, buildId, row, out, why, o);
  }

  bool ReadBlob(std::wstring const& path, uint64_t buildId, RowRec const& row, std::vector<char>& out, std::string& why, Outcome& o)
  {
    o.Code = Fault::None;
    o.Detail.clear();
    out.clear();
    try
    {
      Handle f;
      ClipsHeader h;
      uint64_t size = 0;
      if (!OpenClips(path, Context::Blob, f, h, size, why, o))
        return false;
      if (h.BuildId != buildId)
        return Refuse(o, why, Fault::OtherReading, TextBlobOtherReading, Printf("its BuildId %016llX, the list's %016llX",
          static_cast<unsigned long long>(h.BuildId), static_cast<unsigned long long>(buildId)));
      if (!row.DataBytes)
        return Refuse(o, why, Fault::NoBlob, "it has no data in clips.bin");
      if (row.DataOffset > h.FileBytes || row.DataBytes > h.FileBytes - row.DataOffset)
        return Refuse(o, why, Fault::Damaged, "its place in clips.bin is outside the file: Read them again",
          Printf("%u bytes at %llu, of %llu", row.DataBytes, static_cast<unsigned long long>(row.DataOffset),
            static_cast<unsigned long long>(h.FileBytes)));
      if (row.DataOffset % 16 || row.DataOffset < sizeof(ClipsHeader) || row.DataBytes < gaf::BlobBytes(0, 0, 0, 0))
        return Refuse(o, why, Fault::Damaged, "its place in clips.bin can't hold a clip: Read them again",
          Printf("%u bytes at %llu (blobs are 16-aligned, after the 64-byte header, at least 36 bytes)", row.DataBytes,
            static_cast<unsigned long long>(row.DataOffset)));
      if (row.DataOffset + row.DataBytes > size)
        return Refuse(o, why, Fault::CutShort, "clips.bin is cut short: Read them again", Printf("%llu bytes of its %llu",
          static_cast<unsigned long long>(size), static_cast<unsigned long long>(h.FileBytes)));

      out.resize(row.DataBytes);
      DWORD err = 0;
      uint64_t got = 0;
      if (!SeekTo(f.H, row.DataOffset, err) || !ReadUpTo(f.H, out.data(), row.DataBytes, got, err))
      {
        out.clear();
        return Refuse(o, why, Fault::Io, Printf("clips.bin couldn't be read (error %lu)", err));
      }
      if (got != row.DataBytes)
      {
        out.clear();
        return Refuse(o, why, Fault::CutShort, "clips.bin is cut short: Read them again", "it got shorter while read");
      }
      uint8_t const* p = reinterpret_cast<uint8_t const*>(out.data());
      const uint32_t sum = gaf::Crc32(p, row.DataBytes - 4u);
      uint32_t stored;
      std::memcpy(&stored, p + row.DataBytes - 4u, 4);
      if (sum != stored || sum != row.DataCrc)
      {
        out.clear();
        return Refuse(o, why, Fault::CheckFailed, TextBlobDamaged, Printf("its CRC 0x%08X, its own 0x%08X, the list's 0x%08X",
          sum, stored, row.DataCrc));
      }
      std::string detail;
      const int fit = CheckBlob(p, row.DataBytes, row, detail);
      if (fit)
      {
        out.clear();
        return Refuse(o, why, Fault::Damaged, fit == 2 ? "its data in clips.bin isn't this clip's: Read them again" :
          "its data in clips.bin doesn't add up: Read them again", detail);
      }
      return true;
    }
    catch (std::bad_alloc const&)
    {
      out.clear();
      return CaughtMemory(o, why);
    }
    catch (...)
    {
      out.clear();
      return CaughtOther(o, why);
    }
  }
}
