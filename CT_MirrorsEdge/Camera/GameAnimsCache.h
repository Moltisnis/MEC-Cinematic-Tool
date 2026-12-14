#pragma once
// The Game animations cache's own code: GameAnimsHelper.exe writes index.bin and clips.bin with ClipsWriter and
// IndexWriter; the DLL reads them back with Index, CheckClips / ReadClipsHeader and ReadBlob, each with every check
// (a damaged file is refused, never read out of bounds). The layout is in GameAnimsFormat.h.
// C++14 (compiled into the DLL, the C++17 helper and the tests). No Windows headers here: the .cpp uses the Windows
// API for its files. No function lets an exception out: out of memory comes back as false with why "out of memory".
// The why texts are the UI's own where the design lists them (U20 for the list, U52 for one clip), so the DLL can show
// them as they are; Fault says which kind of refusal it was (Fault::OtherFormat: U22).
#include "GameAnimsFormat.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace game_anims_cache
{
  using game_anims_format::IndexHeader;
  using game_anims_format::BankRec;
  using game_anims_format::StampRec;
  using game_anims_format::RowRec;
  using game_anims_format::ClipsHeader;
  using game_anims_format::BlobHeader;
  using game_anims_format::BlobChannel;

  const uint32_t IndexCap = 64u << 20;        // index.bin is refused over 64 MB (and IndexWriter won't write one)
  // index.bin is refused if any of its strings is over StringCap bytes (its 0 not counted), but the paths: a damaged or
  // edited list with its CRCs made again can't hand the Pose window's list names of megabytes. IndexWriter stores a
  // longer string cut to StringCap at a UTF-8 character's start (the paths aside, below), so a list it writes is never
  // refused for it, nor made bigger by it. (The longest of the real lists' strings, 2026-11-29: 147 bytes.)
  const uint32_t StringCap = 512;
  // The paths (the header's DataRoot, each stamp's Path) have PathCap: the longest path Windows takes, 32,767 UTF-16
  // units, as UTF-8 (3 bytes a unit at most). IndexWriter cuts a path only past PathCap (no Windows path is that long),
  // or to StringCap when it and the longer strings given after it are over 64 MB (IndexWriter::String), so a real path
  // is never cut (a cut one would name another file: a check run every session). One over StringCap is refused when
  // anything else (a name, a bank's or a row's string, ToolsVersion) names it too.
  const uint32_t PathCap = 32767u * 3u;
  const size_t WriteBuffer = 1u << 20;        // ClipsWriter's buffer

  // Why a read or a write was refused, alongside its why text.
  enum class Fault : uint8_t
  {
    None = 0,
    Missing,        // the file isn't there (U4 for index.bin; "clips.bin is missing" for the list's check)
    OpenFailed,     // it couldn't be opened (the why has Windows' error)
    Io,             // a read or a write failed (the why has Windows' error)
    TooBig,         // index.bin is over IndexCap
    CutShort,       // the file is shorter than its header says
    SizeMismatch,   // the file's size isn't the one its header or the list says
    NotOurs,        // its magic isn't the tools'
    OtherFormat,    // another FormatVersion, or a newer DecoderVersion than this code's: U22
    CheckFailed,    // a CRC doesn't match: U20 / U52
    OtherReading,   // clips.bin's BuildId (or decoder) isn't the list's: U20 / U52
    Damaged,        // the CRCs match, but its contents don't hold together (Outcome::Detail says where)
    NoBlob,         // ReadBlob on a row with no data in clips.bin
    Memory,         // out of memory
    Refused,        // a writer was handed something it can't store (the caller's error; nothing was written for it)
    Internal        // an exception other than out of memory was caught (why "internal error")
  };

  // The longer form of a refusal: its kind, and for the log the exact check that failed ("" when the why says it all).
  struct Outcome
  {
    Fault Code = Fault::None;
    std::string Detail;
  };

  // clips.tmp: the blobs, written sequentially through a 1 MB buffer, each 16-aligned; the ClipsHeader is written last.
  class ClipsWriter
  {
  public:
    ClipsWriter();
    ~ClipsWriter();                             // closes the file if still open (without a header: Close wasn't called)
    ClipsWriter(ClipsWriter const&) = delete;
    ClipsWriter& operator=(ClipsWriter const&) = delete;

    bool Open(std::wstring const& tmp, uint64_t buildId, std::string& why);
    // One clip. keyTimes: Keys frames, starting at 0 and rising. kinds: one per channel, 0 quat, 1 vec3, every quat
    // before the first vec3 (the blob's order is the order given: the index's list must be in the same order).
    // values: channel-major (a quat Keys x 4 floats, a vec3 Keys x 3, each key's in turn). A channel whose keys are
    // all bit-equal is stored once in Const; the others are columns of the key rows. Gives the blob's offset in
    // clips.bin, its bytes, its CRC (RowRec::DataOffset, DataBytes, DataCrc) and per channel 1 if it moves, else 0.
    // A refusal of the clip itself (Fault::Refused or Memory) writes nothing and the writer goes on; a write error
    // breaks the writer (every later Add and Close fails, until a new Open).
    bool Add(uint32_t serial, uint32_t keys, uint16_t const* keyTimes, uint8_t const* kinds, size_t channels,
      float const* values, uint64_t& offset, uint32_t& bytes, uint32_t& crc, std::vector<uint8_t>& moving, std::string& why);
    bool Close(uint64_t& fileBytes, std::string& why);     // writes the header at 0 and closes; fileBytes == ClipsBytes
    void Abandon();                                        // closes and deletes the tmp file its last Open made (none if that Open failed)
    Fault LastFault() const { return m_Fault; }
    uint32_t Blobs() const { return m_Blobs; }
    uint64_t Bytes() const { return m_At; }

  private:
    bool Put(void const* p, size_t n, std::string& why);
    bool Flush(std::string& why);
    bool Fail(Fault f, std::string const& text, std::string& why);
    void* m_File;
    std::wstring m_Path;
    std::string m_FileName;
    std::vector<uint8_t> m_Buf, m_Blob;
    size_t m_Used;
    uint64_t m_At, m_BuildId;
    uint32_t m_Blobs;
    bool m_Broken;
    std::string m_BrokenWhy;
    Fault m_Fault;
  };

  // index.tmp: strings, names, banks, stamps, rows and lists, written whole by Write.
  // String, Name, List, Bank, Stamp and Row can't fail by their result: when one runs out of memory (or is handed
  // something it can't store), the writer remembers it and Write fails with that why.
  class IndexWriter
  {
  public:
    IndexWriter();                                         // allocates nothing (the lookups are made on first use)
    ~IndexWriter();
    IndexWriter(IndexWriter const&) = delete;
    IndexWriter& operator=(IndexWriter const&) = delete;
    // Its offset in Strings (the same string once); NoString on failure. One over StringCap bytes is stored cut to
    // StringCap, once for its whole text (looked up by that text, cut only past PathCap, apart from the shorter
    // strings), and its whole text kept aside: Write writes it whole, once, after the other strings, for the header's
    // DataRoot and each stamp's Path that names it, and points only those fields there (the cut copy stays for any other
    // field). The whole texts kept are 64 MB (IndexCap) at most, the oldest let go first (one given again after that is
    // stored again): a path stays cut once it and the longer strings given after it are over 64 MB (the helper gives
    // its paths last).
    // A cut is to the cap or up to 3 bytes less (not inside a UTF-8 character).
    uint32_t String(std::string const& s);
    uint16_t Name(std::string const& joint);               // a provisional id (the same name once, cut to StringCap
                                                           // first); final at Write (sorted)
    uint32_t List(std::vector<uint16_t> const& entries);   // entries hold provisional name ids (or NameUnnamed) and roles
    void Bank(BankRec const& b);
    void Stamp(std::string const& path, uint64_t size, uint64_t lastWrite);
    void Row(RowRec const& r);
    // base gives DecoderVersion, BuildId, ClipsBytes, MadeAt, DataRoot, ToolsVersion (String offsets or NoString) and
    // Reserved; Write sets Magic, FormatVersion, FileBytes, the sections, PlayableRows (rows with StatusPlayable) and
    // both CRCs. The names are sorted by their bytes and every list entry's name bits remapped (role bits and
    // NameUnnamed kept). The finished bytes pass Index's own checks before they are written.
    bool Write(std::wstring const& tmp, IndexHeader const& base, std::string& why);
    bool Write(std::wstring const& tmp, IndexHeader const& base, std::string& why, Outcome& outcome);
    Fault LastFault() const { return m_Fault; }
    uint32_t NameCount() const { return static_cast<uint32_t>(m_Names.size()); }
    uint32_t RowCount() const { return static_cast<uint32_t>(m_Rows.size()); }

  private:
    struct Lookup;                                         // the strings' and names' hash maps (MSVC's allocate when made)
    void Broke(Fault f, char const* text);
    std::unique_ptr<Lookup> m_Lookup;
    std::vector<char> m_Strings;
    std::vector<std::string> m_Names;
    std::vector<uint32_t> m_NameString;
    std::vector<uint16_t> m_Lists;
    std::vector<BankRec> m_Banks;
    std::vector<StampRec> m_Stamps;
    std::vector<RowRec> m_Rows;
    Fault m_Fault = Fault::None;
    std::string m_Why;
  };

  // index.bin, read whole and checked: magic, FormatVersion (another: Fault::OtherFormat), HeaderCrc, DecoderVersion
  // (lower: accepted, OlderDecoder(); higher: Fault::OtherFormat), the 64 MB cap, FileBytes == the file's size,
  // BodyCrc, then every section inside the file and 16-aligned, every string offset inside Strings and 0-terminated,
  // no string in Strings over PathCap bytes, nor over StringCap but the DataRoot and the stamps' paths (and those named
  // by nothing else),
  // every list inside Lists, every list entry's name id < NamesCount (or NameUnnamed), every bank index in range.
  // After a refusal the Index is empty. Its accessors never read outside the file: out of range gives "", a zeroed
  // record or nullptr.
  class Index
  {
  public:
    bool Load(std::wstring const& path, std::string& why);
    bool Load(std::wstring const& path, std::string& why, Outcome& outcome);
    bool Loaded() const { return !m_Bytes.empty(); }
    bool OlderDecoder() const;                             // DecoderVersion < game_anims_format::DecoderVersion (U24)
    IndexHeader const& Header() const;
    uint32_t RowCount() const;
    RowRec const& Row(uint32_t i) const;
    BankRec const& Bank(uint32_t i) const;
    uint32_t BankCount() const;
    StampRec const& Stamp(uint32_t i) const;
    uint32_t StampCount() const;
    char const* Str(uint32_t offset) const;                // "" for NoString
    char const* Name(uint16_t id) const;                   // "" for NameUnnamed (and any id past NamesCount)
    uint32_t NameCount() const;
    uint16_t const* List(RowRec const& r) const;           // r.ListCount entries; nullptr if r's list isn't inside Lists

  private:
    std::vector<char> m_Bytes;
  };

  // clips.bin's header alone: magic, versions, HeaderCrc, and the file's size == its FileBytes.
  bool ReadClipsHeader(std::wstring const& path, ClipsHeader& out, std::string& why);
  bool ReadClipsHeader(std::wstring const& path, ClipsHeader& out, std::string& why, Outcome& outcome);
  // The index loader's whole check of clips.bin against the list: its header as above, then BuildId and
  // DecoderVersion == the list's, and its size == the list's ClipsBytes. The whys are U20's.
  bool CheckClips(std::wstring const& path, IndexHeader const& list, ClipsHeader& out, std::string& why, Outcome& outcome);
  // One blob: clips.bin opened FILE_SHARE_READ | FILE_SHARE_DELETE; its header's magic, versions, CRC and BuildId;
  // the row's range inside the file; the blob's CRC == its own and the row's DataCrc; its header's magic, AnimSerial,
  // Keys, counts, channel table and size (== BlobBytes(...) == DataBytes). The whys are U52's.
  bool ReadBlob(std::wstring const& path, uint64_t buildId, RowRec const& row, std::vector<char>& out, std::string& why);
  bool ReadBlob(std::wstring const& path, uint64_t buildId, RowRec const& row, std::vector<char>& out, std::string& why,
    Outcome& outcome);
}
