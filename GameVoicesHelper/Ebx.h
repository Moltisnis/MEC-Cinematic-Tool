#pragma once
// GameVoicesHelper: the game's EBX files (magic 0x0FB2D1CE), read-only, as the research's reader reads them
// (Spawn_All_2026-11-22\spawn_all_2026-11-22\ebx.py). Fields are found by name (their hash in the file); every read
// is checked against the file's bytes, so a damaged file fails with words instead of reading outside it.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ebx
{
  uint32_t NameHash(char const* s);    // the files' keyword hash: x = 5381; x = (x * 33) ^ byte

  struct Field { uint32_t Hash; uint16_t Type; uint16_t Ref; uint32_t Offset; };
  struct Complex { uint32_t Hash; uint32_t FieldStart; uint8_t FieldCount, Align; uint16_t Type, Size; };
  struct Instance { uint32_t Complex; size_t At; bool HasGuid; uint8_t Guid[16]; };
  struct Import { uint8_t File[16], Inst[16]; };

  class File;

  // A struct or an instance: a complex at a byte offset of the file
  class Obj
  {
  public:
    Obj() {}
    Obj(File const* f, uint32_t cx, size_t at) : m_F(f), m_Cx(cx), m_At(at) {}
    bool Valid() const { return m_F != nullptr; }
    uint32_t TypeHash() const;
    // Integer fields of any width and sign, widened (false: no such field, or not an integer)
    bool Int(char const* name, int64_t& v) const;
    bool F32(char const* name, float& v) const;
    bool Str(char const* name, std::string& v, bool& null) const;   // a string field (null: it holds none)
    bool Guid(char const* name, uint8_t (&g)[16]) const;
    // A class reference: 0 none; 1 an import (Index into the file's imports); 2 an instance of the file
    bool Ref(char const* name, int& kind, uint32_t& index) const;
    // A dynamic array field: its element count, and its elements read by At / AtObj / AtStr / AtInt
    bool Array(char const* name, class Arr& a) const;

  private:
    friend class Arr;
    bool Find(char const* name, Field const*& f, size_t& at) const;
    File const* m_F = nullptr;
    uint32_t m_Cx = 0;
    size_t m_At = 0;
  };

  class Arr
  {
  public:
    uint32_t Count() const { return m_N; }
    bool AtObj(uint32_t k, Obj& o) const;                         // a struct element
    bool AtStr(uint32_t k, std::string& v, bool& null) const;     // a string element
    bool AtInt(uint32_t k, int64_t& v) const;                     // an integer element

  private:
    friend class Obj;
    bool Place(uint32_t k, size_t& at) const;
    File const* m_F = nullptr;
    Field const* m_Elem = nullptr;
    uint32_t m_N = 0;
    size_t m_Base = 0, m_Size = 0, m_Align = 1;
  };

  class File
  {
  public:
    // Reads the header, the type tables and the instances' places; false with why when the file is damaged
    bool Parse(uint8_t const* d, size_t n, std::string& why);
    std::vector<Instance> const& Instances() const { return m_Insts; }
    std::vector<Import> const& Imports() const { return m_Imports; }
    Obj InstanceObj(size_t k) const;
    uint32_t InstanceTypeHash(size_t k) const;

  private:
    friend class Obj;
    friend class Arr;
    bool In(size_t at, size_t n) const { return at <= m_N && n <= m_N - at; }
    bool CStr(uint32_t off, std::string& v, bool& null) const;
    bool ReadInt(Field const& f, size_t at, int64_t& v) const;
    size_t ElemSize(Field const& f) const;
    uint8_t const* m_D = nullptr;
    size_t m_N = 0, m_StrBase = 0, m_StrEnd = 0, m_ArrBase = 0;
    std::vector<Field> m_Fields;
    std::vector<Complex> m_Cx;
    std::vector<Import> m_Imports;
    std::vector<Instance> m_Insts;
    struct ArrRep { uint32_t Offset, Count, Cx; };
    std::vector<ArrRep> m_Arrs;
  };
}
