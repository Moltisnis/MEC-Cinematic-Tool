#pragma once
// GameAnimsHelper: the game's ANT "GD" stream (an animation bank's bytes, as cas::Rebuild gives them), read as it
// arrives, a piece at a time: the header, the type list (REFL) and one data block (DATA) at a time, each held whole
// while it's read; nothing else of the bank is kept. Every object is handed to a Visitor while its block is held.
// Written from the format facts in the Game animations design (GameAnims_2026-11-25\design_round\final.md, 4.5) and
// the research's own readers; field and type names are the bank's own REFL names, used as lookup keys.
//
// Byte order. "GD.STRMb" streams are big-endian (82 of the 84 banks with data); "GD.STRMl" streams are the same layout
// little-endian (the other 2, checked 2026-11-29: GameAnims_2026-11-25\tests\part3a\probe_le2.py). Each value is read
// at its own width in the stream's order, which for "b" streams reads the bytes the design's 32-bit view reads:
//   - type header (32 B): i32 lo, i32 hi, u32 size, u32 align, u32 string offset, u32 string length, 4 flag bytes
//     (not swapped), u32 type id;
//   - field (32 B): u32 type id, u32 size, u32 offset, u32 name offset, u16 count, u16 flags (bit 0: dynamic), u16,
//     u16, u64 field-type REFL offset (the design's "w10 = count << 16 | dynamic bit 0" and "0, field-type offset");
//   - object header (32 B): u64 whose low 32 bits are 0x030E6205 (the design's "+4"), u64, u64 whose low 32 bits are
//     the type id (the design's "+0x14"), u32, u16 = the fields' offset from the header, u16. The fields start there,
//     not always at +32 as the design says: 0x20 on every block's first object, 0x28 on the 87 __base parts (of all
//     84 banks) of 16-aligned types whose header is 8 bytes off a 16-byte boundary (checked 2026-11-29).
// The header word 0 (PackagingType) is big-endian in both. Packaging 2 (the 2 little-endian banks): the stream starts
// at 4. Others: at word 1 (big-endian) + 4. Packaging 3: an export table at 0x3C (its byte count in the big-endian u32
// at 56; 20-byte entries {8-byte hash, 8 zero bytes, u32 little-endian id}).
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace gd
{
  const uint32_t ObjectMagic = 0x030E6205u;
  const size_t DefaultMaxBlock = 64u << 20;     // a type list or data block the tools hold (the game's largest: 5.5 MB)
  const uint32_t MaxBaseParts = 8;              // an object and its __base parts

  namespace detail { struct Types; struct Block; }
  class Object;

  // A dynamic array field: Count elements of ElementSize bytes at Data, in the bank's byte order, inside the
  // object's data block (valid only during Visitor::OnObject). The element readers return 0 for k >= Count or an
  // element too small for the value; Element gives a struct element, read by field name.
  struct ArrayView
  {
    char const* ElementType = "";   // the element type's name in the bank's REFL
    uint32_t Count = 0, ElementSize = 0;
    uint8_t const* Data = nullptr;
    bool Little = false;            // the bank's byte order

    bool Is(char const* elementType) const;
    uint8_t U8At(uint32_t k) const;
    uint16_t U16At(uint32_t k) const;
    int16_t I16At(uint32_t k) const;
    uint32_t U32At(uint32_t k) const;
    float F32At(uint32_t k) const;
    uint32_t GuidIdAt(uint32_t k) const;   // a Guid element's asset id (its first 4 bytes)
    bool Element(uint32_t k, Object& out) const;

  private:
    friend class Object;
    detail::Types const* m_Types = nullptr;
    detail::Block const* m_Block = nullptr;
    int32_t m_Type = -1;
  };

  // One object of a data block: the block's first object and its __base chain (or a struct element of an array).
  // Fields are looked up by name, the derived type first, then down the __base chain. Each getter returns false when
  // the field isn't there, isn't of a type it reads, or doesn't lie inside the block. The integer getters widen:
  // U16 reads UInt8 / UInt16 fields, U32 UInt8 / UInt16 / UInt32, I16 Int8 / Int16; the others read their own type
  // only (U8: UInt8, F32: Float, Bool: Bool, GuidId: Guid, String: String, Array: any dynamic array).
  class Object
  {
  public:
    Object() {}
    uint32_t Id() const;              // its __guid's asset id (0: it has none)
    char const* TypeName() const;     // the derived type's name
    bool U8(char const* field, uint8_t& v) const;
    bool U16(char const* field, uint16_t& v) const;
    bool I16(char const* field, int16_t& v) const;
    bool U32(char const* field, uint32_t& v) const;
    bool F32(char const* field, float& v) const;
    bool Bool(char const* field, bool& v) const;
    bool GuidId(char const* field, uint32_t& v) const;
    bool String(char const* field, std::string& v) const;   // up to its first 0 (or its whole length)
    bool Array(char const* field, ArrayView& v) const;
    bool Has(char const* field) const;
    bool Little() const;              // the bank's byte order
    uint64_t At() const;              // its header's offset in the stream (for logs)

  private:
    friend struct ArrayView;
    friend class Stream;
    struct Part { uint8_t const* Fields; int32_t Type; };
    bool Find(char const* name, uint8_t const*& at, int32_t& fieldIndex) const;
    detail::Types const* m_Types = nullptr;
    detail::Block const* m_Block = nullptr;
    Part m_Parts[MaxBaseParts] = {};
    uint32_t m_PartCount = 0;
    uint64_t m_At = 0;
  };

  struct Export { uint8_t Hash[8]; uint32_t Id; };

  class Visitor
  {
  public:
    virtual ~Visitor() {}
    // Once, when the header is read (before any object). exports: packaging 3's export table, else empty.
    virtual void Header(uint32_t packaging, std::vector<Export> const& exports) { (void)packaging; (void)exports; }
    // Every data block's object, in stream order. false stops the stream (why is the reason Feed gives).
    virtual bool OnObject(Object const& o, std::string& why) = 0;
    // A line for the log: an array or string whose two counts differ (the design's "n != n2 is logged").
    virtual void Log(std::string const& line) { (void)line; }
  };

  // Counts for logs and tests.
  struct StreamStats
  {
    uint32_t Packaging = 0;
    bool Little = false;
    uint64_t StrmAt = 0, End = 0;     // the stream's offset and the offset it says it ends at
    uint64_t ReflBytes = 0;
    uint32_t Types = 0, Fields = 0, DuplicateTypeIds = 0;
    uint64_t Blocks = 0, LargestBlock = 0, CountMismatches = 0;
    uint64_t Copied = 0, Direct = 0;  // bytes of data blocks held by copy / read in place in a piece given to Feed
  };

  // Feed the bank's bytes in order, in pieces of any size, then Finish. Feed and Finish return false with why once
  // the stream fails (and every later call returns false with the same why).
  class Stream
  {
  public:
    explicit Stream(Visitor& v, size_t maxBlock = DefaultMaxBlock);
    ~Stream();
    bool Feed(uint8_t const* p, size_t n, std::string& why);
    bool Finish(std::string& why);    // true when the data ended exactly where the stream says it ends
    StreamStats const& Stats() const { return m_Stats; }
    uint64_t Position() const { return m_Pos; }   // bytes fed so far

  private:
    Stream(Stream const&) = delete;
    Stream& operator=(Stream const&) = delete;
    enum Phase { PHead, PPre, PReflHead, PRefl, PBlockHead, PBlock, PDone, PFailed };
    bool FeedPieces(uint8_t const* p, size_t n, std::string& why);
    bool Fail(std::string const& text, std::string& why);
    bool Grow(size_t need, std::string& why);      // the unit buffer holds at least need bytes
    bool Unit(uint8_t const* u, size_t n, std::string& why);   // m_Need bytes of the current unit are in hand
    bool HeadDone(uint8_t const* u, std::string& why);
    bool PreDone(uint8_t const* u, std::string& why);
    bool ReflHeadDone(uint8_t const* u, std::string& why);
    bool ReflDone(uint8_t const* u, size_t n, std::string& why);
    bool BlockHeadDone(uint8_t const* u, std::string& why);
    bool BlockDone(uint8_t const* u, size_t n, std::string& why);
    void Next(std::string& why);                   // after a unit: the next block's header, or the end
    Visitor& m_V;
    size_t m_Max;
    Phase m_Phase = PHead;
    bool m_InCall = false;
    std::string m_Why;
    std::unique_ptr<uint8_t[]> m_Buf;
    size_t m_Cap = 0, m_Have = 0, m_Need = 8;     // the current unit's bytes in m_Buf, and how many it needs
    uint64_t m_Pos = 0, m_UnitAt = 0;
    std::unique_ptr<detail::Types> m_Types;
    StreamStats m_Stats;
  };

  namespace detail
  {
    // Tests only: every unit (header, type list, block) is copied into a new buffer of exactly its size (nothing
    // is read in place in Feed's pieces), so a page guard after (or before) each allocation catches any read
    // outside the unit.
    extern bool ExactBuffersForTests;
  }
}
