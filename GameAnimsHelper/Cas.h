#pragma once
// GameAnimsHelper: the game's cas catalogs (cas.cat) and cas archives, read-only. A res is found by its sha1 in the
// catalogs, then its blocks (LZ4, stored, zlib) are decoded, or its patch delta is applied to its base, as one stream:
// the bytes go to a Sink a block at a time, with no copy of the whole res in memory.
// Written from the format facts in the Game animations design (GameAnims_2026-11-25\design_round\final.md, 4.4):
// the LZ4 decoder from the LZ4 block format, zlib through ufbx_inflate (MIT, in the project), the patch delta from its
// instruction semantics, checked byte for byte against the banks the research rebuilt.
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace sb { struct Roots; }

namespace cas
{
  struct Sha1
  {
    uint8_t B[20];
    bool operator==(Sha1 const& o) const;
    bool operator!=(Sha1 const& o) const { return !(*this == o); }
    bool operator<(Sha1 const& o) const;
    std::string Hex() const;                    // 40 lower-case hex digits
  };

  struct Place { std::wstring File; uint64_t Offset; uint32_t Size; };   // a full entry: its cas file, offset, size

  class Catalog
  {
  public:
    // Reads every <side>\gameconfigurations\*\cas.cat of r, Data's then Patch's (each side's packages in name order).
    // Keeps only the wanted sha1s' full entries and patch deltas, and the full entries of those deltas' bases and
    // deltas. Patch's entry wins over Data's; on one side the first one found is kept. A catalog that can't be opened
    // or read fails the load (sharing, optional: set when Windows refused a file by sharing).
    bool Load(sb::Roots const& r, std::vector<Sha1> const& wanted, std::string& why, bool* sharing = nullptr);
    bool Full(Sha1 const& s, Place& at) const;
    bool Delta(Sha1 const& s, Sha1& base, Sha1& delta) const;
    std::vector<std::wstring> const& FilesRead() const { return m_FilesRead; }   // the cas.cat files read
    std::string Show(std::wstring const& file) const;    // a file's name for why texts: relative to the data root when under it
    size_t FullCount() const { return m_Full.size(); }
    size_t DeltaCount() const { return m_Delta.size(); }

  private:
    struct FullRec { uint32_t File, Offset, Size; uint8_t Side; };
    struct DeltaRec { Sha1 Base, Delta; uint8_t Side; };
    std::wstring m_Root;
    std::vector<std::wstring> m_CasFiles, m_FilesRead;
    std::map<Sha1, FullRec> m_Full;
    std::map<Sha1, DeltaRec> m_Delta;
  };

  // Why a rebuild failed. Sharing: Windows refused a cas file by sharing (ERROR_SHARING_VIOLATION / ERROR_LOCK_VIOLATION).
  // Missing: the sha1 (or its patch's base or delta) isn't in the catalogs, or its cas file isn't there. BlockKind: a block
  // kind or patch instruction the tools don't read. Sizes: the data doesn't decode or its sizes don't add up. Io: another
  // read error, or a cas file shorter than its catalog says. Memory: out of memory. Cancelled: the Sink returned false.
  enum class Fail { None, Sharing, Missing, BlockKind, Sizes, Io, Memory, Cancelled };

  // Gets the res's bytes in order, a piece at a time (at most one decoded block); returns false to stop the rebuild.
  typedef std::function<bool(uint8_t const* bytes, size_t n)> Sink;

  // Rebuilds the res sha into sink: a full entry's blocks, or its patch delta applied to its base. The total must be
  // originalSize. One thread at a time (it reuses one 1 MB read buffer and its block buffers between calls).
  // The cas files are read through read-only file mappings (detail::MappedRange): no handle of a cas file stays open
  // while its bank is read, so the game can open that file meanwhile with any share mode.
  bool Rebuild(Catalog const& c, Sha1 const& sha, uint64_t originalSize, Sink const& sink, Fail& fail, std::string& why);

  char const* FailWord(Fail f);   // "none", "sharing", "missing", "blockkind", "sizes", "io", "memory", "cancelled"

  // The pieces, for the tests.
  namespace detail
  {
    const uint32_t MaxBlockBytes = 16u << 20;    // a block's decompressed size the tools take (the game's are 64 KB)

    enum Lz4Error { Lz4Ok, Lz4InputEnds, Lz4ZeroOffset, Lz4FarOffset, Lz4OutputOver, Lz4OutputShort };
    // One LZ4 block (the LZ4 block format): src[0, srcBytes) must decode to exactly dstBytes. at: the input offset of
    // the sequence that failed.
    Lz4Error Lz4Block(uint8_t const* src, size_t srcBytes, uint8_t* dst, size_t dstBytes, size_t& at);
    char const* Lz4Text(Lz4Error e);

    // zlib (header and Adler-32 checked) through ufbx_inflate, with one retain buffer reused between calls.
    class Inflater
    {
    public:
      Inflater();
      ~Inflater();
      // the decompressed size, or ufbx_inflate's negative error; dstBytes is the most it may write
      ptrdiff_t Run(uint8_t const* src, size_t srcBytes, uint8_t* dst, size_t dstBytes);
    private:
      Inflater(Inflater const&) = delete;
      Inflater& operator=(Inflater const&) = delete;
      void* m_Retain;
    };

    const size_t WindowBytes = 4u << 20;         // a view's most bytes (from an offset rounded down to the granularity)

    // The bytes [0, End) of one cas file, read through a read-only mapping of exactly that size. Open makes the mapping
    // and closes the file's handle at once (as sb::MappedFile does for toc, sb and cas.cat): while it is read no share
    // access is held, so another program's open of the file with share mode 0 succeeds, and Windows refuses to shorten
    // the file while the mapping exists (SetEndOfFile: ERROR_USER_MAPPED_FILE). Copy copies out of views of at most
    // Window bytes, starting at an offset rounded down to the allocation granularity, one view mapped at a time; a page
    // that can't be read in (EXCEPTION_IN_PAGE_ERROR) is an error, as a ReadFile error would be. The view and the mapping
    // are released by Close or the destructor (the bank's end).
    class MappedRange
    {
    public:
      enum Result { Ok, OpenFailed, SizeFailed, Short, MapFailed };
      MappedRange() {}
      ~MappedRange() { Close(); }
      // OpenFailed / SizeFailed / MapFailed: Error is GetLastError's. Short: the file (FileBytes) ends before end.
      Result Open(std::wstring const& file, uint64_t end);
      // n bytes at at, into dst: false when they aren't inside [0, End) (Error ERROR_HANDLE_EOF), a view couldn't be
      // mapped (Error: MapViewOfFile's), or a page couldn't be read in (Error: the in-page error's status as a Win32 error,
      // PageError true)
      bool Copy(uint64_t at, uint8_t* dst, size_t n);
      void Close();
      void SetWindow(size_t bytes);              // for the tests: rounded up to the granularity (WindowBytes by default)
      uint64_t End() const { return m_End; }
      uint8_t const* View() const { return m_View; }   // for the tests: the view mapped now (nullptr: none)
      uint64_t FileBytes = 0;                    // the file's size, as Open read it
      unsigned long Error = 0;
      bool PageError = false;
    private:
      MappedRange(MappedRange const&) = delete;
      MappedRange& operator=(MappedRange const&) = delete;
      void* m_Mapping = nullptr;
      uint8_t const* m_View = nullptr;
      uint64_t m_ViewAt = 0, m_End = 0;
      size_t m_ViewBytes = 0, m_Window = WindowBytes;
    };

    // Counts of the mapped reads since the last Reset, for the tests: views mapped, copies that took more than one view,
    // bytes copied, and the most views mapped at one time.
    struct ReadCounts { uint64_t Views = 0, SplitCopies = 0, Bytes = 0; int Mapped = 0, MostMapped = 0; };
    ReadCounts& Counts();
  }
}
