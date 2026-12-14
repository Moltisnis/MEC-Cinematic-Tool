#pragma once
// GameAnimsHelper: the game's data root, its superbundles (toc + sb, DbObject files) and the animation banks they list
// (res of resType 0x51A3C853), read-only. The DbObject reader is a pull parser: it walks the mapped file entry by entry
// and builds no tree (a 20 MB sb would make a 100-200 MB one). Written from the format facts in the Game animations
// design (GameAnims_2026-11-25\design_round\final.md, 4.3).
#include "Cas.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sb
{
  struct Roots { std::wstring Game, Root, DataSide, PatchSide; };   // DataSide / PatchSide: <root>\Data\Win32, <root>\Patch\Win32 ("" if absent)

  struct AntRes
  {
    std::string Name, Bundle, Superbundle;      // Superbundle: its path under Win32 with no extension, '/' between folders
    cas::Sha1 Sha;
    uint64_t Size, OriginalSize;
    bool Patch;                                 // listed by the Patch side's superbundle
  };

  const uint32_t AntStateResType = 0x51A3C853u;
  const uint64_t StubBytes = 200;               // originalSize <= this: a stub, nothing to read
  const uint64_t SmallSb = 100;                 // an sb of at most this many bytes isn't read

  // root = game when data is empty, else data (absolute, or relative to game). DataSide / PatchSide matched
  // case-insensitively. Fails (why) when neither side has a Win32\gameconfigurations\*\cas.cat ("notgame").
  bool FindRoots(std::wstring const& game, std::wstring const& data, Roots& out, std::string& why);

  // Every superbundle (*.toc found under both sides, recursively; Patch wins per name), its sb's bundles[].res[] with
  // resType 0x51A3C853: name, sha1, size, originalSize. Each name is kept once (the first: Patch's superbundles first,
  // each side in name order). skipped gets one log line per superbundle skipped (its toc doesn't say cas, or its sb
  // isn't there) and per duplicate name. filesRead gets every toc and sb read. A toc or sb that can't be opened or read
  // fails the list (sharing, optional: set when Windows refused one by sharing).
  bool ListAntRes(Roots const& r, std::vector<AntRes>& out, std::vector<std::wstring>& filesRead,
    std::vector<std::string>& skipped, std::string& why, bool* sharing = nullptr);

  // ---- shared utilities (also used by Cas.cpp and main.cpp)
  std::string Utf8(std::wstring const& w);
  std::wstring Wide(std::string const& s);
  std::string Fmt(char const* fmt, ...);
  std::wstring Join(std::wstring const& a, std::wstring const& b);    // a\b
  std::wstring FullPath(std::wstring const& p);                       // GetFullPathNameW, no trailing '\' (but "X:\")
  bool IsAbsolute(std::wstring const& p);
  bool IsDir(std::wstring const& p);
  bool IsFile(std::wstring const& p);
  bool SameNoCase(std::wstring const& a, std::wstring const& b);
  // the sub-folders (or files) of dir, by name, sorted case-insensitively; symbolic links followed
  std::vector<std::wstring> ListDir(std::wstring const& dir, bool folders);
  std::string Relative(std::wstring const& path, std::wstring const& root);   // path under root, else the whole path (UTF-8)
  // A path for the texts that can reach the DLL (result.txt, helper.log's warning lines, which it copies into CT.log):
  // "the game folder" for the game folder itself, relative to it when under it, else the whole path as given (UTF-8)
  std::string ShowPath(std::wstring const& path, std::wstring const& game);

  // A file mapped read-only (file-backed, clean pages: no commit). Opened with FILE_SHARE_READ | FILE_SHARE_WRITE |
  // FILE_SHARE_DELETE; a 0-byte file maps to Data() == nullptr, Size() == 0.
  class MappedFile
  {
  public:
    MappedFile() {}
    ~MappedFile() { Close(); }
    bool Open(std::wstring const& path, std::string& why, bool* sharing);   // why: "couldn't be opened (...)" etc.
    void Close();
    uint8_t const* Data() const { return m_View; }
    size_t Size() const { return m_Size; }
  private:
    MappedFile(MappedFile const&) = delete;
    MappedFile& operator=(MappedFile const&) = delete;
    uint8_t const* m_View = nullptr;
    size_t m_Size = 0;
  };

  // ---- DbObject pull parser
  // A type byte: kind = byte & 0x1F; bit 0x80 clear: a 0-terminated name follows; byte 0 ends a list or object.
  // Sizes are LEB128; a string's size counts its terminating 0. Files starting 00 D1 CE 01 hold the object at 0x22C.
  enum DbKind : uint8_t
  {
    DbList = 0x01, DbObject = 0x02, DbBool = 0x06, DbString = 0x07, DbI32 = 0x08, DbI64 = 0x09,
    DbF32 = 0x0B, DbF64 = 0x0C, DbGuid = 0x0F, DbSha1 = 0x10, DbBlob = 0x13
  };
  const size_t DbHeaderBytes = 0x22C;

  struct DbEntry
  {
    uint8_t Type = 0, Kind = 0;                 // the type byte, and its kind (Type & 0x1F)
    char const* Name = nullptr; size_t NameLen = 0;   // no name: nullptr, 0
    uint8_t const* Value = nullptr; size_t Size = 0;  // list/object: its contents; string: its text without the 0; blob: its bytes; else the fixed bytes
    size_t At = 0;                              // the type byte's offset in the file
    bool Is(char const* name) const;            // its name is name
    bool Int(int64_t& v) const;                 // I32 or I64
    bool Bool(bool& v) const;
    std::string Str() const;                    // a string's text
  };

  enum class DbStep { Entry, End, Failed };

  // Walks one list's or object's entries, in a file image [file, file + fileBytes).
  class DbCursor
  {
  public:
    DbCursor() {}
    DbCursor(uint8_t const* file, size_t fileBytes, size_t begin, size_t end) : m_D(file), m_N(fileBytes), m_P(begin), m_End(end) {}
    // Entry: e is the next entry. End: the type byte 0, or the contents' end. Failed: detail says why, e.g.
    // "an unknown entry kind 0x03 at 0x1F4" (the callers put "its file %s couldn't be read (%s)" around it).
    DbStep Next(DbEntry& e, std::string& detail);
    DbCursor Enter(DbEntry const& list) const;  // over a list's or object's contents
    size_t At() const { return m_P; }
  private:
    uint8_t const* m_D = nullptr;
    size_t m_N = 0, m_P = 0, m_End = 0;
  };

  // The file's one top-level entry (after the 0x22C header when the file starts 00 D1 CE 01).
  bool DbRoot(uint8_t const* file, size_t bytes, DbEntry& root, std::string& detail);
}
