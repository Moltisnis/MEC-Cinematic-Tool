// GameAnimsHelper: the GD stream parser. See Gd.h.
#include "Gd.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace gd
{
  namespace detail
  {
    bool ExactBuffersForTests = false;

    enum Prim : uint8_t
    {
      PrimStruct, PrimBool, PrimInt8, PrimUInt8, PrimInt16, PrimUInt16, PrimInt32, PrimUInt32, PrimInt64, PrimUInt64,
      PrimFloat, PrimDouble, PrimGuid, PrimString, PrimDataRef
    };

    struct FieldRec
    {
      uint32_t Name;              // into Types::Names
      uint32_t Offset, Size;
      uint16_t Count, Flags;      // Flags bit 0: a dynamic array
      int32_t Type;               // index into Types::T; -1: a removed field (size 0, no type)
      uint64_t TypeOffset;        // its type's REFL offset, as the bank gives it
    };

    struct TypeRec
    {
      uint32_t Name;
      uint32_t Id, Size, Align, ElementSize;
      uint32_t FirstField, FieldCount;
      int32_t BaseField;          // the index (into Types::F) of its "__base" DataRef field, or -1
      Prim Kind;
    };

    struct Types
    {
      bool Little = false;
      std::string Names;
      std::vector<TypeRec> T;
      std::vector<FieldRec> F;
      std::unordered_map<uint32_t, int32_t> ById;
      char const* Name(uint32_t at) const { return Names.c_str() + at; }
    };

    struct Block { uint8_t const* Begin; uint8_t const* End; uint8_t const* Main; uint64_t At; };
  }

  namespace
  {
    using detail::FieldRec;
    using detail::TypeRec;
    using detail::Types;
    using detail::Prim;

    std::string Fmt(char const* fmt, ...)
    {
      char buf[512];
      va_list a;
      va_start(a, fmt);
      int n = vsnprintf(buf, sizeof buf, fmt, a);
      va_end(a);
      if (n < 0)
        return std::string();
      return std::string(buf, (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1);
    }

    uint16_t Rd16(uint8_t const* p, bool little)
    {
      return little ? (uint16_t)((unsigned)p[0] | (unsigned)p[1] << 8) : (uint16_t)((unsigned)p[0] << 8 | (unsigned)p[1]);
    }
    uint32_t Rd32(uint8_t const* p, bool little)
    {
      return little ? (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24
                    : (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
    }
    uint64_t Rd64(uint8_t const* p, bool little)
    {
      uint64_t a = Rd32(p, little), b = Rd32(p + 4, little);
      return little ? (b << 32 | a) : (a << 32 | b);
    }
    uint32_t Be32(uint8_t const* p) { return Rd32(p, false); }

    struct PrimName { char const* Name; Prim Kind; uint32_t Bytes; };
    const PrimName Prims[] = {
      { "Bool", detail::PrimBool, 1 }, { "Int8", detail::PrimInt8, 1 }, { "UInt8", detail::PrimUInt8, 1 },
      { "Int16", detail::PrimInt16, 2 }, { "UInt16", detail::PrimUInt16, 2 }, { "Int32", detail::PrimInt32, 4 },
      { "UInt32", detail::PrimUInt32, 4 }, { "Int64", detail::PrimInt64, 8 }, { "UInt64", detail::PrimUInt64, 8 },
      { "Float", detail::PrimFloat, 4 }, { "Double", detail::PrimDouble, 8 }, { "Guid", detail::PrimGuid, 16 },
      { "String", detail::PrimString, 16 }, { "DataRef", detail::PrimDataRef, 8 },
    };

    uint32_t PrimBytes(Prim k)
    {
      for (auto const& p : Prims)
        if (p.Kind == k)
          return p.Bytes;
      return 0;
    }

    // bytes [p, p + n) inside the block
    bool Inside(detail::Block const* b, uint8_t const* p, uint64_t n)
    {
      if (!b || p < b->Begin || p > b->End)
        return false;
      return n <= (uint64_t)(b->End - p);
    }

    // the block's bytes [Main + off, Main + off + n): false if outside
    bool FromMain(detail::Block const* b, uint64_t off, uint64_t n, uint8_t const*& at)
    {
      const uint64_t room = (uint64_t)(b->End - b->Main);
      if (off > room || n > room - off)
        return false;
      at = b->Main + off;
      return true;
    }
  }

  // ------------------------------------------------------------------ ArrayView

  bool ArrayView::Is(char const* elementType) const { return elementType && strcmp(ElementType, elementType) == 0; }

  uint8_t ArrayView::U8At(uint32_t k) const { return k < Count && ElementSize >= 1 ? Data[(size_t)k * ElementSize] : 0; }
  uint16_t ArrayView::U16At(uint32_t k) const { return k < Count && ElementSize >= 2 ? Rd16(Data + (size_t)k * ElementSize, Little) : 0; }
  int16_t ArrayView::I16At(uint32_t k) const { return (int16_t)U16At(k); }
  uint32_t ArrayView::U32At(uint32_t k) const { return k < Count && ElementSize >= 4 ? Rd32(Data + (size_t)k * ElementSize, Little) : 0; }
  uint32_t ArrayView::GuidIdAt(uint32_t k) const { return k < Count && ElementSize >= 16 ? Rd32(Data + (size_t)k * ElementSize, Little) : 0; }

  float ArrayView::F32At(uint32_t k) const
  {
    uint32_t u = U32At(k);
    float f;
    memcpy(&f, &u, 4);
    return f;
  }

  bool ArrayView::Element(uint32_t k, Object& out) const
  {
    if (!m_Types || !m_Block || m_Type < 0 || k >= Count || !Data || m_Types->T[(size_t)m_Type].Kind != detail::PrimStruct)
      return false;
    uint8_t const* at = Data + (size_t)k * ElementSize;
    if (!Inside(m_Block, at, ElementSize))
      return false;
    out = Object();
    out.m_Types = m_Types;
    out.m_Block = m_Block;
    out.m_Parts[0].Fields = at;
    out.m_Parts[0].Type = m_Type;
    out.m_PartCount = 1;
    out.m_At = m_Block->At + (uint64_t)(at - m_Block->Begin);
    return true;
  }

  // ------------------------------------------------------------------ Object

  bool Object::Find(char const* name, uint8_t const*& at, int32_t& fieldIndex) const
  {
    if (!m_Types || !name)
      return false;
    for (uint32_t i = 0; i < m_PartCount; ++i)
    {
      TypeRec const& t = m_Types->T[(size_t)m_Parts[i].Type];
      for (uint32_t j = 0; j < t.FieldCount; ++j)
      {
        FieldRec const& f = m_Types->F[(size_t)t.FirstField + j];
        if (f.Size == 0 || f.Type < 0 || strcmp(m_Types->Name(f.Name), name) != 0)
          continue;
        // the derived type's field hides a base's of the same name, readable or not
        uint8_t const* p = m_Parts[i].Fields;
        if ((uint64_t)f.Offset > (uint64_t)(m_Block->End - p) || !Inside(m_Block, p + f.Offset, f.Size))
          return false;
        at = p + f.Offset;
        fieldIndex = (int32_t)(t.FirstField + j);
        return true;
      }
    }
    return false;
  }

  uint32_t Object::Id() const
  {
    uint32_t id = 0;
    return GuidId("__guid", id) ? id : 0;
  }

  char const* Object::TypeName() const
  {
    return m_Types && m_PartCount ? m_Types->Name(m_Types->T[(size_t)m_Parts[0].Type].Name) : "";
  }

  bool Object::Little() const { return m_Types && m_Types->Little; }
  uint64_t Object::At() const { return m_At; }

  bool Object::Has(char const* field) const
  {
    uint8_t const* p = nullptr;
    int32_t fi = -1;
    return Find(field, p, fi);
  }

  namespace
  {
    // a scalar field: not dynamic, one element, at least its type's own size
    bool Scalar(Types const* t, int32_t fi, Prim& kind)
    {
      FieldRec const& f = t->F[(size_t)fi];
      if ((f.Flags & 1) || f.Count > 1)
        return false;
      kind = t->T[(size_t)f.Type].Kind;
      uint32_t need = PrimBytes(kind);
      return need && f.Size >= need;
    }
  }

  bool Object::U8(char const* field, uint8_t& v) const
  {
    uint8_t const* p;
    int32_t fi;
    Prim k;
    if (!Find(field, p, fi) || !Scalar(m_Types, fi, k) || k != detail::PrimUInt8)
      return false;
    v = p[0];
    return true;
  }

  bool Object::U16(char const* field, uint16_t& v) const
  {
    uint8_t const* p;
    int32_t fi;
    Prim k;
    if (!Find(field, p, fi) || !Scalar(m_Types, fi, k))
      return false;
    if (k == detail::PrimUInt8)
      v = p[0];
    else if (k == detail::PrimUInt16)
      v = Rd16(p, m_Types->Little);
    else
      return false;
    return true;
  }

  bool Object::I16(char const* field, int16_t& v) const
  {
    uint8_t const* p;
    int32_t fi;
    Prim k;
    if (!Find(field, p, fi) || !Scalar(m_Types, fi, k))
      return false;
    if (k == detail::PrimInt8)
      v = (int16_t)(int8_t)p[0];
    else if (k == detail::PrimInt16)
      v = (int16_t)Rd16(p, m_Types->Little);
    else
      return false;
    return true;
  }

  bool Object::U32(char const* field, uint32_t& v) const
  {
    uint8_t const* p;
    int32_t fi;
    Prim k;
    if (!Find(field, p, fi) || !Scalar(m_Types, fi, k))
      return false;
    if (k == detail::PrimUInt8)
      v = p[0];
    else if (k == detail::PrimUInt16)
      v = Rd16(p, m_Types->Little);
    else if (k == detail::PrimUInt32)
      v = Rd32(p, m_Types->Little);
    else
      return false;
    return true;
  }

  bool Object::F32(char const* field, float& v) const
  {
    uint8_t const* p;
    int32_t fi;
    Prim k;
    if (!Find(field, p, fi) || !Scalar(m_Types, fi, k) || k != detail::PrimFloat)
      return false;
    uint32_t u = Rd32(p, m_Types->Little);
    memcpy(&v, &u, 4);
    return true;
  }

  bool Object::Bool(char const* field, bool& v) const
  {
    uint8_t const* p;
    int32_t fi;
    Prim k;
    if (!Find(field, p, fi) || !Scalar(m_Types, fi, k) || k != detail::PrimBool)
      return false;
    v = p[0] != 0;
    return true;
  }

  bool Object::GuidId(char const* field, uint32_t& v) const
  {
    uint8_t const* p;
    int32_t fi;
    Prim k;
    if (!Find(field, p, fi) || !Scalar(m_Types, fi, k) || k != detail::PrimGuid)
      return false;
    v = Rd32(p, m_Types->Little);
    return true;
  }

  bool Object::String(char const* field, std::string& v) const
  {
    uint8_t const* p;
    int32_t fi;
    Prim k;
    if (!Find(field, p, fi) || !Scalar(m_Types, fi, k) || k != detail::PrimString)
      return false;
    const uint32_t n = Rd32(p, m_Types->Little);
    const uint64_t off = Rd64(p + 8, m_Types->Little);
    if (n == 0)
    {
      v.clear();
      return true;
    }
    uint8_t const* s = nullptr;
    if (!FromMain(m_Block, off, n, s))
      return false;
    void const* z = memchr(s, 0, n);
    v.assign((char const*)s, z ? (size_t)((uint8_t const*)z - s) : (size_t)n);
    return true;
  }

  bool Object::Array(char const* field, ArrayView& v) const
  {
    uint8_t const* p;
    int32_t fi;
    if (!Find(field, p, fi))
      return false;
    FieldRec const& f = m_Types->F[(size_t)fi];
    if (!(f.Flags & 1) || f.Size < 16)
      return false;
    TypeRec const& et = m_Types->T[(size_t)f.Type];
    const uint32_t n = Rd32(p, m_Types->Little);
    const uint64_t off = Rd64(p + 8, m_Types->Little);
    ArrayView a;
    a.ElementType = m_Types->Name(et.Name);
    a.Count = n;
    a.ElementSize = et.ElementSize;
    a.Little = m_Types->Little;
    a.m_Types = m_Types;
    a.m_Block = m_Block;
    a.m_Type = f.Type;
    if (n)
    {
      uint8_t const* d = nullptr;
      if (!FromMain(m_Block, off, (uint64_t)n * et.ElementSize, d))
        return false;
      a.Data = d;
    }
    v = a;
    return true;
  }

  // ------------------------------------------------------------------ Stream

  Stream::Stream(Visitor& v, size_t maxBlock) : m_V(v), m_Max(maxBlock), m_Types(new detail::Types) {}
  Stream::~Stream() {}

  bool Stream::Fail(std::string const& text, std::string& why)
  {
    m_Phase = PFailed;
    m_Why = text;
    why = text;
    return false;
  }

  bool Stream::Grow(size_t need, std::string& why)
  {
    if (detail::ExactBuffersForTests)
    {
      if (m_Cap == need && m_Buf)
        return true;
    }
    else if (m_Cap >= need)
      return true;
    if (need > m_Max + 16)
      return Fail(Fmt("its data asks for a %llu-byte piece, more than the %llu the tools take", (unsigned long long)need,
        (unsigned long long)m_Max), why);
    // A unit grows when its header is read (at most 16 bytes held then): the old buffer is freed before the new one
    // is made, so the peak is one buffer of the largest unit, not two.
    if (m_Have <= 16)
    {
      uint8_t held[16];
      if (m_Have)
        memcpy(held, m_Buf.get(), m_Have);
      m_Buf.reset();
      m_Cap = 0;
      m_Buf.reset(new uint8_t[need]);
      if (m_Have)
        memcpy(m_Buf.get(), held, m_Have);
    }
    else
    {
      std::unique_ptr<uint8_t[]> b(new uint8_t[need]);
      memcpy(b.get(), m_Buf.get(), m_Have);
      m_Buf.swap(b);
    }
    m_Cap = need;
    return true;
  }

  bool Stream::Feed(uint8_t const* p, size_t n, std::string& why)
  {
    // a Feed that didn't return (std::bad_alloc went on to the caller) leaves the stream half-way: it stays failed
    if (m_InCall)
      return Fail("its reading was broken off (out of memory)", why);
    m_InCall = true;
    const bool ok = FeedPieces(p, n, why);
    m_InCall = false;
    return ok;
  }

  bool Stream::FeedPieces(uint8_t const* p, size_t n, std::string& why)
  {
    if (m_Phase == PFailed)
    {
      why = m_Why;
      return false;
    }
    while (n)
    {
      if (m_Phase == PDone)
        return Fail(Fmt("its data goes on past where it says it ends (0x%llX)", (unsigned long long)m_Stats.End), why);
      // A whole data block inside this piece: read in place, with no copy.
      if (m_Phase == PBlockHead && m_Have == 0 && n >= 16 && !detail::ExactBuffersForTests)
      {
        if (!BlockHeadDone(p, why))
          return false;
        if (n >= m_Need)
        {
          const size_t size = m_Need;
          m_Pos += size;
          m_Stats.Direct += size;
          if (!BlockDone(p, size, why))
            return false;
          p += size;
          n -= size;
          Next(why);
          continue;
        }
        // else: copied below, from its first byte (m_Phase is PBlock now)
      }
      const size_t take = n < m_Need - m_Have ? n : m_Need - m_Have;
      if (!Grow(m_Need, why))
        return false;
      memcpy(m_Buf.get() + m_Have, p, take);
      m_Have += take;
      m_Pos += take;
      p += take;
      n -= take;
      if (m_Have == m_Need && !Unit(m_Buf.get(), m_Have, why))
        return false;
    }
    return true;
  }

  bool Stream::Finish(std::string& why)
  {
    if (m_InCall)
      return Fail("its reading was broken off (out of memory)", why);
    if (m_Phase == PFailed)
    {
      why = m_Why;
      return false;
    }
    if (m_Phase == PDone)
      return true;
    if (m_Phase == PHead || m_Phase == PPre)
      return Fail(Fmt("its data ends at 0x%llX, inside its header", (unsigned long long)m_Pos), why);
    return Fail(Fmt("its data ends at 0x%llX, not where it says (0x%llX)", (unsigned long long)m_Pos,
      (unsigned long long)m_Stats.End), why);
  }

  bool Stream::Unit(uint8_t const* u, size_t n, std::string& why)
  {
    switch (m_Phase)
    {
    case PHead: return HeadDone(u, why);
    case PPre: return PreDone(u, why);
    case PReflHead: return ReflHeadDone(u, why);
    case PRefl:
      if (!ReflDone(u, n, why))
        return false;
      Next(why);
      return true;
    case PBlockHead: return BlockHeadDone(u, why);
    case PBlock:
      m_Stats.Copied += n;
      if (!BlockDone(u, n, why))
        return false;
      Next(why);
      return true;
    default:
      return Fail("its reading went wrong (an unknown step)", why);
    }
  }

  void Stream::Next(std::string&)
  {
    m_Have = 0;
    m_UnitAt = m_Pos;
    if (m_Pos == m_Stats.End)
      m_Phase = PDone;
    else
    {
      m_Phase = PBlockHead;
      m_Need = 16;
    }
  }

  bool Stream::HeadDone(uint8_t const* u, std::string& why)
  {
    m_Stats.Packaging = Be32(u);
    const uint64_t strm = m_Stats.Packaging == 2 ? 4 : (uint64_t)Be32(u + 4) + 4;
    m_Stats.StrmAt = strm;
    if (strm + 16 > m_Max)
      return Fail(Fmt("its header (packaging %u) puts its GD stream at 0x%llX, past the %llu bytes the tools take",
        m_Stats.Packaging, (unsigned long long)strm, (unsigned long long)m_Max), why);
    m_Need = (size_t)strm + 16;
    m_Phase = PPre;
    return true;
  }

  bool Stream::PreDone(uint8_t const* u, std::string& why)
  {
    const size_t strm = (size_t)m_Stats.StrmAt;
    uint8_t const* s = u + strm;
    if (memcmp(s, "GD.STRM", 7) != 0 || (s[7] != 'b' && s[7] != 'l'))
      return Fail(Fmt("its GD stream isn't at 0x%llX, where its header puts it", (unsigned long long)strm), why);
    const bool little = s[7] == 'l';
    m_Types->Little = little;
    m_Stats.Little = little;
    const uint32_t size = Rd32(s + 8, little);
    m_Stats.End = (uint64_t)strm + size;
    if (size < 16 + 24)
      return Fail(Fmt("its GD stream says it is %u bytes, too short for its type list", size), why);
    std::vector<Export> exports;
    if (m_Stats.Packaging == 3)
    {
      if (strm < 0x3C)
        return Fail(Fmt("its header is 0x%llX bytes, too short for its export table", (unsigned long long)strm), why);
      const uint32_t bytes = Be32(u + 56);
      if (bytes % 20 || (uint64_t)0x3C + bytes > strm)
        return Fail(Fmt("its export table (%u bytes) doesn't fit its header (0x%llX bytes)", bytes, (unsigned long long)strm), why);
      exports.resize(bytes / 20);
      for (size_t k = 0; k < exports.size(); ++k)
      {
        uint8_t const* e = u + 0x3C + 20 * k;
        memcpy(exports[k].Hash, e, 8);
        exports[k].Id = Rd32(e + 16, true);
      }
    }
    m_V.Header(m_Stats.Packaging, exports);
    m_Have = 0;
    m_UnitAt = m_Pos;
    m_Need = 16;
    m_Phase = PReflHead;
    return true;
  }

  bool Stream::ReflHeadDone(uint8_t const* u, std::string& why)
  {
    const bool little = m_Types->Little;
    if (memcmp(u, "GD.REFL", 7) != 0 || u[7] != (little ? 'l' : 'b'))
      return Fail(Fmt("its type list isn't where its GD stream puts it (0x%llX)", (unsigned long long)m_UnitAt), why);
    const uint32_t size = Rd32(u + 8, little);
    m_Stats.ReflBytes = size;
    if (size < 24)
      return Fail(Fmt("its type list says it is %u bytes, too short to be one", size), why);
    if (size > m_Max)
      return Fail(Fmt("its type list is %u bytes, more than the %llu the tools take", size, (unsigned long long)m_Max), why);
    if (m_UnitAt + size > m_Stats.End)
      return Fail(Fmt("its type list runs past its GD stream's end (0x%llX)", (unsigned long long)m_Stats.End), why);
    m_Need = size;
    m_Phase = PRefl;
    return true;
  }

  bool Stream::ReflDone(uint8_t const* u, size_t n, std::string& why)
  {
    Types& ty = *m_Types;
    const bool little = ty.Little;
    auto bad = [&](std::string const& d) { return Fail("its type list is damaged (" + d + ")", why); };
    // u64 type count at REFL+16, then u64 offsets relative to REFL+16
    const uint64_t count = Rd64(u + 16, little);
    if (count > (n - 24) / 8)
      return bad(Fmt("%llu types don't fit its %llu bytes", (unsigned long long)count, (unsigned long long)n));
    std::unordered_map<uint64_t, int32_t> byOffset;
    ty.T.reserve((size_t)count);
    std::vector<uint64_t> offsets((size_t)count);
    for (uint64_t k = 0; k < count; ++k)
    {
      const uint64_t toff = Rd64(u + 24 + 8 * k, little);
      offsets[(size_t)k] = toff;
      if (toff > n - 16 || n - 16 - toff < 32)
        return bad(Fmt("type %llu lies outside it", (unsigned long long)k));
      uint8_t const* o = u + 16 + toff;
      const uint64_t room = n - 16 - toff;              // bytes from the type header to the list's end
      const int32_t lo = (int32_t)Rd32(o, little), hi = (int32_t)Rd32(o + 4, little);
      const uint32_t size = Rd32(o + 8, little), align = Rd32(o + 12, little);
      const uint32_t so = Rd32(o + 16, little), sl = Rd32(o + 20, little), tid = Rd32(o + 28, little);
      const int64_t nf = (int64_t)hi - (int64_t)lo + 1;
      if (nf < 0)
        return bad(Fmt("type %llu has %lld fields", (unsigned long long)k, (long long)nf));
      if (32 + (uint64_t)nf * 32 != so)
        return bad(Fmt("type %llu's fields don't end where its names start", (unsigned long long)k));
      if ((uint64_t)so + sl > room)
        return bad(Fmt("type %llu's names lie outside it", (unsigned long long)k));
      uint8_t const* strs = o + so;
      auto name = [&](uint32_t at, uint32_t& pool) -> bool
      {
        if (at >= sl)
          return false;
        void const* z = memchr(strs + at, 0, sl - at);
        if (!z)
          return false;
        pool = (uint32_t)ty.Names.size();
        ty.Names.append((char const*)strs + at, (size_t)((uint8_t const*)z - (strs + at)));
        ty.Names.push_back('\0');
        return true;
      };
      TypeRec t = {};
      if (!name(1, t.Name))
        return bad(Fmt("type %llu's name runs past its names", (unsigned long long)k));
      t.Id = tid;
      t.Size = size;
      t.Align = align;
      t.FirstField = (uint32_t)ty.F.size();
      t.FieldCount = (uint32_t)nf;
      t.BaseField = -1;
      t.Kind = detail::PrimStruct;
      for (int64_t j = 0; j < nf; ++j)
      {
        uint8_t const* r = o + 32 + 32 * j;
        FieldRec f = {};
        f.Size = Rd32(r + 4, little);
        f.Offset = Rd32(r + 8, little);
        f.Count = Rd16(r + 16, little);
        f.Flags = Rd16(r + 18, little);
        f.TypeOffset = Rd64(r + 24, little);
        f.Type = -1;
        if (!name(Rd32(r + 12, little), f.Name))
          return bad(Fmt("a field name of %s runs past its names", ty.Name(t.Name)));
        ty.F.push_back(f);
      }
      const int32_t index = (int32_t)ty.T.size();
      ty.T.push_back(t);
      byOffset.emplace(toff, index);
      if (!ty.ById.emplace(tid, index).second)
        ++m_Stats.DuplicateTypeIds;
    }
    // primitive kinds and sizes, element sizes, then every field's type
    for (TypeRec& t : ty.T)
    {
      char const* nm = ty.Name(t.Name);
      for (auto const& p : Prims)
        if (strcmp(nm, p.Name) == 0)
        {
          if (t.Size != p.Bytes)
            return bad(Fmt("type %s is %u bytes, not %u", nm, t.Size, p.Bytes));
          t.Kind = p.Kind;
        }
      const uint64_t es = t.Align > 1 ? ((uint64_t)t.Size + t.Align - 1) / t.Align * t.Align : t.Size;
      if (es > 0xFFFFFFFFull)
        return bad(Fmt("type %s has an alignment the tools don't read (%u)", nm, t.Align));
      t.ElementSize = (uint32_t)es;
    }
    for (TypeRec& t : ty.T)
      for (uint32_t j = 0; j < t.FieldCount; ++j)
      {
        FieldRec& f = ty.F[(size_t)t.FirstField + j];
        auto it = byOffset.find(f.TypeOffset);
        if (it != byOffset.end())
          f.Type = it->second;
        else if (f.Size != 0)
          return bad(Fmt("field %s of %s names no type", ty.Name(f.Name), ty.Name(t.Name)));
        if (f.Type >= 0 && t.BaseField < 0 && !(f.Flags & 1) && ty.T[(size_t)f.Type].Kind == detail::PrimDataRef &&
          f.Size >= 8 && strcmp(ty.Name(f.Name), "__base") == 0)
          t.BaseField = (int32_t)(t.FirstField + j);
      }
    m_Stats.Types = (uint32_t)ty.T.size();
    m_Stats.Fields = (uint32_t)ty.F.size();
    return true;
  }

  bool Stream::BlockHeadDone(uint8_t const* u, std::string& why)
  {
    const bool little = m_Types->Little;
    if (memcmp(u, "GD.DATA", 7) != 0 || u[7] != (little ? 'l' : 'b'))
      return Fail(Fmt("there is no data block at 0x%llX", (unsigned long long)m_UnitAt), why);
    const uint32_t size = Rd32(u + 8, little);
    if (size < 48)
      return Fail(Fmt("a data block at 0x%llX is %u bytes, too small for an object", (unsigned long long)m_UnitAt, size), why);
    if (size > m_Max)
      return Fail(Fmt("a data block at 0x%llX is %u bytes, more than the %llu the tools take", (unsigned long long)m_UnitAt,
        size, (unsigned long long)m_Max), why);
    if (m_UnitAt + size > m_Stats.End)
      return Fail(Fmt("a data block at 0x%llX runs past its GD stream's end (0x%llX)", (unsigned long long)m_UnitAt,
        (unsigned long long)m_Stats.End), why);
    m_Need = size;
    m_Phase = PBlock;
    return true;
  }

  bool Stream::BlockDone(uint8_t const* u, size_t n, std::string& why)
  {
    Types const& ty = *m_Types;
    const bool little = ty.Little;
    detail::Block blk = { u, u + n, u + 16, m_UnitAt };
    ++m_Stats.Blocks;
    if (n > m_Stats.LargestBlock)
      m_Stats.LargestBlock = n;
    Object o;
    o.m_Types = m_Types.get();
    o.m_Block = &blk;
    o.m_At = m_UnitAt + 16;
    // the object at block + 16, then its __base parts (DataRefs from the same first header)
    uint8_t const* h = blk.Main;
    for (;;)
    {
      const uint64_t at = m_UnitAt + (uint64_t)(h - u);
      const uint32_t magic = (uint32_t)Rd64(h, little);
      if (magic != ObjectMagic)
        return Fail(Fmt("the object at 0x%llX isn't one (its header word is 0x%08X, not 0x%08X)", (unsigned long long)at,
          magic, ObjectMagic), why);
      const uint32_t tid = (uint32_t)Rd64(h + 0x10, little);
      auto it = ty.ById.find(tid);
      if (it == ty.ById.end())
        return Fail(Fmt("the object at 0x%llX has a type id 0x%08X its type list doesn't have", (unsigned long long)at, tid), why);
      if (o.m_PartCount == MaxBaseParts)
        return Fail(Fmt("the object at 0x%llX has a __base chain longer than %u parts", (unsigned long long)o.m_At, MaxBaseParts), why);
      // its fields' offset from its header: the u16 at +0x1C (32; 40 for a part of a 16-aligned type whose header
      // is 8 bytes off a 16-byte boundary, so that its fields are 16-aligned)
      const uint32_t fieldsAt = Rd16(h + 0x1C, little);
      if (fieldsAt < 32 || !Inside(&blk, h, fieldsAt))
        return Fail(Fmt("the object at 0x%llX has its fields at +%u, not after its header", (unsigned long long)at, fieldsAt), why);
      Object::Part& part = o.m_Parts[o.m_PartCount++];
      part.Fields = h + fieldsAt;
      part.Type = it->second;
      TypeRec const& t = ty.T[(size_t)part.Type];
      if (t.BaseField < 0)
        break;
      FieldRec const& bf = ty.F[(size_t)t.BaseField];
      if ((uint64_t)bf.Offset > (uint64_t)(blk.End - part.Fields) || !Inside(&blk, part.Fields + bf.Offset, 8))
        return Fail(Fmt("the object at 0x%llX has a __base field outside its data block", (unsigned long long)at), why);
      const uint64_t ref = Rd64(part.Fields + bf.Offset, little);
      if (ref == 0)
        break;
      uint8_t const* next = nullptr;
      if (!FromMain(&blk, ref, 32, next))
        return Fail(Fmt("the object at 0x%llX has a __base outside its data block", (unsigned long long)at), why);
      h = next;
    }
    // every dynamic array's and string's two counts
    for (uint32_t i = 0; i < o.m_PartCount; ++i)
    {
      TypeRec const& t = ty.T[(size_t)o.m_Parts[i].Type];
      for (uint32_t j = 0; j < t.FieldCount; ++j)
      {
        FieldRec const& f = ty.F[(size_t)t.FirstField + j];
        if (f.Type < 0 || f.Size < 16 || !((f.Flags & 1) || ty.T[(size_t)f.Type].Kind == detail::PrimString))
          continue;
        uint8_t const* p = o.m_Parts[i].Fields;
        if ((uint64_t)f.Offset > (uint64_t)(blk.End - p) || !Inside(&blk, p + f.Offset, 8))
          continue;
        const uint32_t a = Rd32(p + f.Offset, little), b = Rd32(p + f.Offset + 4, little);
        if (a != b)
        {
          if (++m_Stats.CountMismatches <= 20)
            m_V.Log(Fmt("the object at 0x%llX (%s) has %s with counts %u and %u", (unsigned long long)o.m_At,
              o.TypeName(), ty.Name(f.Name), a, b));
        }
      }
    }
    std::string w;
    if (!m_V.OnObject(o, w))
      return Fail(w.empty() ? std::string("its reading was stopped") : w, why);
    return true;
  }
}
