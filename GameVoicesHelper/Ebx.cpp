// GameVoicesHelper: the EBX reader (Ebx.h)
#include "Ebx.h"
#include <cstring>

namespace ebx
{
  namespace
  {
    uint16_t U16(uint8_t const* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
    uint32_t U32(uint8_t const* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
    uint64_t U64(uint8_t const* p) { return (uint64_t)U32(p) | ((uint64_t)U32(p + 4) << 32); }
    uint32_t Kind(uint16_t type) { return (type >> 4) & 0x1F; }
    const uint32_t Base = 0x0002B581u;   // NameHash("$"), checked in Parse
    const int MaxDepth = 16;             // base classes followed at most
  }

  uint32_t NameHash(char const* s)
  {
    uint32_t x = 5381;
    for (; *s; ++s)
      x = (x * 33) ^ (uint8_t)*s;
    return x;
  }

  bool File::Parse(uint8_t const* d, size_t n, std::string& why)
  {
    m_D = d;
    m_N = n;
    m_Fields.clear();
    m_Cx.clear();
    m_Imports.clear();
    m_Insts.clear();
    m_Arrs.clear();
    if (NameHash("$") != Base)
    {
      why = "the base-class name hash is wrong (a build error)";
      return false;
    }
    if (n < 0x40)
    {
      why = "it is shorter than its header";
      return false;
    }
    if (U32(d) != 0x0FB2D1CEu)
    {
      why = "it doesn't start with the EBX magic";
      return false;
    }
    uint32_t absStr = U32(d + 4), nImp = U32(d + 12);
    uint32_t nInstRep = U16(d + 16), nGuidRep = U16(d + 18), nCx = U16(d + 22), nFld = U16(d + 24), lenName = U16(d + 26);
    uint32_t lenStr = U32(d + 28), nArrRep = U32(d + 32), lenPayload = U32(d + 36);
    size_t p = 0x40;
    if (nImp > (n - p) / 32)
    {
      why = "its imports run past its end";
      return false;
    }
    for (uint32_t k = 0; k < nImp; ++k, p += 32)
    {
      Import im;
      memcpy(im.File, d + p, 16);
      memcpy(im.Inst, d + p + 16, 16);
      m_Imports.push_back(im);
    }
    if (!In(p, lenName))
    {
      why = "its names run past its end";
      return false;
    }
    p += lenName;
    if (!In(p, (size_t)nFld * 16))
    {
      why = "its fields run past its end";
      return false;
    }
    for (uint32_t k = 0; k < nFld; ++k, p += 16)
      m_Fields.push_back(Field{ U32(d + p), U16(d + p + 4), U16(d + p + 6), U32(d + p + 8) });
    if (!In(p, (size_t)nCx * 16))
    {
      why = "its types run past its end";
      return false;
    }
    for (uint32_t k = 0; k < nCx; ++k, p += 16)
      m_Cx.push_back(Complex{ U32(d + p), U32(d + p + 4), d[p + 8], d[p + 9], U16(d + p + 10), U16(d + p + 12) });
    for (Complex const& c : m_Cx)
      if (c.FieldStart > nFld || c.FieldCount > nFld - c.FieldStart)
      {
        why = "a type's fields lie outside its field table";
        return false;
      }
    if (!In(p, (size_t)nInstRep * 4))
    {
      why = "its instance counts run past its end";
      return false;
    }
    std::vector<std::pair<uint32_t, uint32_t>> reps;
    for (uint32_t k = 0; k < nInstRep; ++k, p += 4)
      reps.push_back(std::make_pair((uint32_t)U16(d + p), (uint32_t)U16(d + p + 2)));
    while (p % 16)
      ++p;
    if (!In(p, (size_t)nArrRep * 12))
    {
      why = "its arrays table runs past its end";
      return false;
    }
    for (uint32_t k = 0; k < nArrRep; ++k, p += 12)
      m_Arrs.push_back(ArrRep{ U32(d + p), U32(d + p + 4), U32(d + p + 8) });
    if ((uint64_t)absStr + lenStr + lenPayload > n)
    {
      why = "its strings and data run past its end";
      return false;
    }
    m_StrBase = absStr;
    m_StrEnd = n;
    size_t payload = (size_t)absStr + lenStr;
    m_ArrBase = payload + lenPayload;
    // (the research reader's rule: pad to the type's alignment, the GUID if exported, 8 more bytes unless the
    // alignment is 4; the instance starts 8 bytes before that)
    p = payload;
    for (uint32_t ri = 0; ri < reps.size(); ++ri)
    {
      uint32_t ci = reps[ri].first;
      if (ci >= m_Cx.size())
      {
        why = "an instance's type isn't in its type table";
        return false;
      }
      size_t al = m_Cx[ci].Align ? m_Cx[ci].Align : 1;
      for (uint32_t k = 0; k < reps[ri].second; ++k)
      {
        while (p % al)
          ++p;
        Instance in;
        in.Complex = ci;
        in.HasGuid = ri < nGuidRep;
        memset(in.Guid, 0, sizeof(in.Guid));
        if (in.HasGuid)
        {
          if (!In(p, 16))
          {
            why = "an instance's GUID runs past its end";
            return false;
          }
          memcpy(in.Guid, d + p, 16);
          p += 16;
        }
        if (al != 4)
          p += 8;
        if (p < 8 || !In(p - 8, m_Cx[ci].Size))
        {
          why = "an instance runs past its end";
          return false;
        }
        in.At = p - 8;
        m_Insts.push_back(in);
        p = in.At + m_Cx[ci].Size;
      }
    }
    return true;
  }

  Obj File::InstanceObj(size_t k) const
  {
    return k < m_Insts.size() ? Obj(this, m_Insts[k].Complex, m_Insts[k].At) : Obj();
  }

  uint32_t File::InstanceTypeHash(size_t k) const
  {
    return k < m_Insts.size() ? m_Cx[m_Insts[k].Complex].Hash : 0;
  }

  bool File::CStr(uint32_t off, std::string& v, bool& null) const
  {
    v.clear();
    null = off == 0xFFFFFFFFu;
    if (null)
      return true;
    size_t at = m_StrBase + off;
    if (at >= m_StrEnd)
      return false;
    void const* z = memchr(m_D + at, 0, m_StrEnd - at);
    if (!z)
      return false;
    v.assign((char const*)m_D + at, (char const*)z);
    return true;
  }

  bool File::ReadInt(Field const& f, size_t at, int64_t& v) const
  {
    uint32_t t = Kind(f.Type);
    size_t w = 0;
    switch (t)
    {
    case 0x0A: case 0x0B: case 0x0C: w = 1; break;
    case 0x0D: case 0x0E: w = 2; break;
    case 0x08: case 0x0F: case 0x10: w = 4; break;
    case 0x11: case 0x12: case 0x17: w = 8; break;
    default: return false;
    }
    if (!In(at, w))
      return false;
    uint8_t const* p = m_D + at;
    switch (t)
    {
    case 0x0A: case 0x0C: v = p[0]; break;
    case 0x0B: v = (int8_t)p[0]; break;
    case 0x0D: v = (int16_t)U16(p); break;
    case 0x0E: v = U16(p); break;
    case 0x08: case 0x0F: v = (int32_t)U32(p); break;
    case 0x10: v = U32(p); break;
    default: v = (int64_t)U64(p); break;
    }
    return true;
  }

  size_t File::ElemSize(Field const& f) const
  {
    switch (Kind(f.Type))
    {
    case 0x02: return f.Ref < m_Cx.size() ? m_Cx[f.Ref].Size : 0;
    case 0x0A: case 0x0B: case 0x0C: return 1;
    case 0x0D: case 0x0E: return 2;
    case 0x11: case 0x12: case 0x14: case 0x17: return 8;
    case 0x15: return 16;
    case 0x16: return 20;
    default: return 4;   // refs, strings, file refs, arrays, 32-bit values (the research reader's default too)
    }
  }

  uint32_t Obj::TypeHash() const
  {
    return m_F && m_Cx < m_F->m_Cx.size() ? m_F->m_Cx[m_Cx].Hash : 0;
  }

  bool Obj::Find(char const* name, Field const*& f, size_t& at) const
  {
    if (!m_F)
      return false;
    uint32_t want = NameHash(name);
    uint32_t cx = m_Cx;
    for (int depth = 0; depth < MaxDepth && cx < m_F->m_Cx.size(); ++depth)
    {
      Complex const& c = m_F->m_Cx[cx];
      uint32_t base = 0xFFFFFFFFu;
      // (a derived type's own field wins over its base's of the same name, as the research reader's last write)
      for (uint32_t k = c.FieldStart; k < c.FieldStart + c.FieldCount; ++k)
      {
        Field const& x = m_F->m_Fields[k];
        if (x.Hash == Base && base == 0xFFFFFFFFu)
          base = x.Ref;
        else if (x.Hash == want)
        {
          f = &x;
          at = m_At + x.Offset;
          return true;
        }
      }
      cx = base;
    }
    return false;
  }

  bool Obj::Int(char const* name, int64_t& v) const
  {
    Field const* f;
    size_t at;
    return Find(name, f, at) && m_F->ReadInt(*f, at, v);
  }

  bool Obj::F32(char const* name, float& v) const
  {
    Field const* f;
    size_t at;
    if (!Find(name, f, at) || Kind(f->Type) != 0x13 || !m_F->In(at, 4))
      return false;
    uint32_t u = U32(m_F->m_D + at);
    memcpy(&v, &u, 4);
    return true;
  }

  bool Obj::Str(char const* name, std::string& v, bool& null) const
  {
    Field const* f;
    size_t at;
    if (!Find(name, f, at) || Kind(f->Type) != 0x07 || !m_F->In(at, 4))
      return false;
    return m_F->CStr(U32(m_F->m_D + at), v, null);
  }

  bool Obj::Guid(char const* name, uint8_t (&g)[16]) const
  {
    Field const* f;
    size_t at;
    if (!Find(name, f, at) || Kind(f->Type) != 0x15 || !m_F->In(at, 16))
      return false;
    memcpy(g, m_F->m_D + at, 16);
    return true;
  }

  bool Obj::Ref(char const* name, int& kind, uint32_t& index) const
  {
    Field const* f;
    size_t at;
    if (!Find(name, f, at) || Kind(f->Type) != 0x03 || !m_F->In(at, 4))
      return false;
    uint32_t v = U32(m_F->m_D + at);
    kind = v == 0 ? 0 : (v & 0x80000000u) ? 1 : 2;
    index = kind == 1 ? (v & 0x7FFFFFFFu) : kind == 2 ? v - 1 : 0;
    return true;
  }

  bool Obj::Array(char const* name, Arr& a) const
  {
    a = Arr();
    Field const* f;
    size_t at;
    if (!Find(name, f, at) || Kind(f->Type) != 0x04 || !m_F->In(at, 4))
      return false;
    uint32_t idx = U32(m_F->m_D + at);
    if (idx >= m_F->m_Arrs.size())
      return false;
    File::ArrRep const& r = m_F->m_Arrs[idx];
    if (r.Cx >= m_F->m_Cx.size() || m_F->m_Cx[r.Cx].FieldCount == 0)
      return false;
    Field const& e = m_F->m_Fields[m_F->m_Cx[r.Cx].FieldStart];
    a.m_F = m_F;
    a.m_Elem = &e;
    a.m_N = r.Count;
    a.m_Base = m_F->m_ArrBase + r.Offset;
    a.m_Size = m_F->ElemSize(e);
    a.m_Align = 1;
    if (Kind(e.Type) == 0x02 && e.Ref < m_F->m_Cx.size() && m_F->m_Cx[e.Ref].Align > 1)
      a.m_Align = m_F->m_Cx[e.Ref].Align;
    if (a.m_Base < m_F->m_ArrBase || a.m_Base > m_F->m_N)
      return false;
    return true;
  }

  bool Arr::Place(uint32_t k, size_t& at) const
  {
    if (!m_F || k >= m_N || m_Size == 0)
      return false;
    // (each element padded to its type's alignment in the file, as the research reader walks them)
    size_t p = m_Base;
    if (m_Size % m_Align == 0)
    {
      while (p % m_Align)
        ++p;
      if ((uint64_t)k * m_Size > m_F->m_N)
        return false;
      p += (size_t)k * m_Size;
    }
    else
      for (uint32_t i = 0;; ++i)
      {
        while (p % m_Align)
          ++p;
        if (i == k)
          break;
        p += m_Size;
        if (p > m_F->m_N)
          return false;
      }
    at = p;
    return m_F->In(p, m_Size);
  }

  bool Arr::AtObj(uint32_t k, Obj& o) const
  {
    size_t at;
    if (!m_Elem || Kind(m_Elem->Type) != 0x02 || m_Elem->Ref >= m_F->m_Cx.size() || !Place(k, at))
      return false;
    o = Obj(m_F, m_Elem->Ref, at);
    return true;
  }

  bool Arr::AtStr(uint32_t k, std::string& v, bool& null) const
  {
    size_t at;
    if (!m_Elem || Kind(m_Elem->Type) != 0x07 || !Place(k, at))
      return false;
    return m_F->CStr(U32(m_F->m_D + at), v, null);
  }

  bool Arr::AtInt(uint32_t k, int64_t& v) const
  {
    size_t at;
    return m_Elem && Place(k, at) && m_F->ReadInt(*m_Elem, at, v);
  }
}
