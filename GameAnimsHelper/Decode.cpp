// GameAnimsHelper: the clip decoders. See Decode.h.
#include "Decode.h"
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace decode
{
  namespace
  {
    const double Pi = 3.14159265358979323846;
    const uint64_t MaxValues = 16u << 20;      // floats one decoded clip may hold (64 MB; the game's largest: 1.3 M)
    const uint32_t MaxKeys = 1u << 20;         // keys one clip may have (the game's are u16 for DCT and VBR)
    const uint32_t MaxChannels = 65535;        // a DofIndex is a u16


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

    bool Bad(std::string& why, std::string const& text)
    {
      why = text;
      return false;
    }

    // The bases, as cosines (DCT: T[n][0] = 0.25, T[n][k] = cos((2n+1)k pi/16)/2; VBR: 0.125 and /4; VBR's
    // ln(k + 2)), computed in the same order as the Python decoders, one call at a time.
    struct Tables
    {
      double Dct[8][8], Vbr[8][8], Ln[8];
      Tables()
      {
#pragma loop(no_vector)
        for (int n = 0; n < 8; ++n)
#pragma loop(no_vector)
          for (int k = 0; k < 8; ++k)
          {
            const double c = std::cos((double)((2 * n + 1) * k) * Pi / 16);
            Dct[n][k] = k == 0 ? 0.25 : c / 2;
            Vbr[n][k] = k == 0 ? 0.125 : c / 4;
          }
#pragma loop(no_vector)
        for (int k = 0; k < 8; ++k)
          Ln[k] = std::log((double)(k + 2));
      }
    };
    Tables const& Tab()
    {
      static const Tables t;
      return t;
    }

    std::string Missing(char const* field) { return Fmt("its field %s is missing or can't be read", field); }

    bool GetU32(gd::Object const& a, char const* f, uint32_t& v, std::string& why)
    {
      return a.U32(f, v) || Bad(why, Missing(f));
    }
    bool GetU16(gd::Object const& a, char const* f, uint16_t& v, std::string& why)
    {
      return a.U16(f, v) || Bad(why, Missing(f));
    }
    bool GetF32(gd::Object const& a, char const* f, float& v, std::string& why)
    {
      return a.F32(f, v) || Bad(why, Missing(f));
    }
    bool GetArray(gd::Object const& a, char const* f, char const* type, gd::ArrayView& v, std::string& why)
    {
      if (!a.Array(f, v))
        return Bad(why, Missing(f));
      if (!v.Is(type))
        return Bad(why, Fmt("its field %s is an array of %s, not of %s", f, v.ElementType, type));
      return true;
    }

    // the AnimationAsset base fields every codec has
    bool Base(gd::Object const& a, Clip& o, std::string& why)
    {
      return GetU32(a, "CodecType", o.Codec, why) && GetU16(a, "EndFrame", o.EndFrame, why) &&
        GetF32(a, "TrimOffset", o.TrimOffset, why);
    }

    bool KeyTimesOk(int64_t const* k, size_t n, uint32_t end)
    {
      if (n == 0 || k[0] != 0 || k[n - 1] != (int64_t)end)
        return false;
      for (size_t i = 1; i < n; ++i)
        if (k[i] <= k[i - 1])
          return false;
      return true;
    }

    bool KeysFit(uint32_t n, std::string& why)
    {
      if (n > MaxKeys)
        return Bad(why, Fmt("it has %u keys, more than the tools take (%u)", n, MaxKeys));
      return true;
    }

    // Values sized for this clip. A bigger clip than any before gets a buffer of exactly its size, the old one freed
    // first (so the peak is one clip's values, not the old buffer and a grown one together).
    bool RoomFor(Clip& o, uint64_t values, std::string& why)
    {
      if (values > MaxValues)
        return Bad(why, Fmt("it would decode to %llu values, more than the tools take (%llu)", (unsigned long long)values,
          (unsigned long long)MaxValues));
      if (values > o.Values.capacity())
      {
        std::vector<float>().swap(o.Values);
        o.Values.reserve((size_t)values);
      }
      o.Values.resize((size_t)values);
      return true;
    }

    // After the values: every played value a finite number, the quats' unit check (tolerance <= 0: none, an
    // informational note over 0.01 instead), WorstQuat, then the quats normalised.
    bool Finish(Clip& o, double tolerance, std::string& why)
    {
      for (size_t i = 0; i < o.Values.size(); ++i)
        if (!std::isfinite(o.Values[i]))
          return Bad(why, Fmt("its value %llu isn't a finite number", (unsigned long long)i));
      const size_t quatFloats = (size_t)o.Quats * o.Keys * 4;
      double worst = 0;
      for (size_t i = 0; i < quatFloats; i += 4)
      {
        const double e = QuatError(&o.Values[i]);
        if (e > worst)
          worst = e;
      }
      o.WorstQuat = (float)worst;
      if (tolerance > 0 && worst > tolerance)
        return Bad(why, Fmt("its quaternions are up to %.4f from unit length (more than %.2f)", worst, tolerance));
      if (tolerance <= 0 && worst > 0.01)
        o.Notes |= NoteQuatNorm;
      for (size_t i = 0; i < quatFloats; i += 4)
      {
        float* q = &o.Values[i];
        const double d = (double)q[0] * q[0] + (double)q[1] * q[1] + (double)q[2] * q[2] + (double)q[3] * q[3];
        if (!(d > 0))
          return Bad(why, Fmt("its quaternion %llu (of channel %llu) has no length", (unsigned long long)(i / 4 % o.Keys),
            (unsigned long long)(i / 4 / o.Keys)));
        Normalise(q);
      }
      return true;
    }

    // one channel's keys: a constant repeated, or read with a stride
    void Repeat(float* dst, float const* v, uint32_t width, uint32_t keys)
    {
      for (uint32_t k = 0; k < keys; ++k)
        for (uint32_t c = 0; c < width; ++c)
          dst[(size_t)k * width + c] = v[c];
    }
  }

  void Clip::Clear()
  {
    Keys = 0;
    KeyTimes.clear();
    Channels.clear();
    Values.clear();
    FloatsDropped = 0;
    WorstQuat = 0.f;
    Cycle = false;
    Codec = 0;
    EndFrame = 0;
    TrimOffset = 0.f;
    Quats = Vecs = 0;
    DofsWanted = 0;
    DofsExact = false;
    Notes = 0;
  }

  void Normalise(float q[4])
  {
    const double d = (double)q[0] * q[0] + (double)q[1] * q[1] + (double)q[2] * q[2] + (double)q[3] * q[3];
    const double s = 1.0 / std::sqrt(d);
    for (int c = 0; c < 4; ++c)
      q[c] = (float)(q[c] * s);
  }

  double QuatError(float const q[4])
  {
    const double d = (double)q[0] * q[0] + (double)q[1] * q[1] + (double)q[2] * q[2] + (double)q[3] * q[3];
    return std::fabs(std::sqrt(d) - 1.0);
  }

  bool CheckDofs(Clip const& c, uint32_t dofCount, std::string& why)
  {
    if (c.DofsExact && dofCount != c.DofsWanted)
      return Bad(why, Fmt("its channel map has %u DOFs, not %u", dofCount, c.DofsWanted));
    if (!c.DofsExact && c.DofsWanted > dofCount)
      return Bad(why, Fmt("its channel map points past its %u DOFs", dofCount));
    return true;
  }

  // ------------------------------------------------------------------ bit readers

  namespace detail
  {
    bool MsbBits::Read(uint32_t width, int64_t& v)
    {
      if (width == 0)
      {
        v = 0;
        return true;
      }
      if (width > 32 || m_P + width > m_Bits)
        return false;
      uint64_t x = 0;
      // the bytes holding bits [p, p + width), big-endian, then the window's low bits
      const uint64_t b0 = m_P >> 3, b1 = (m_P + width + 7) >> 3;
      for (uint64_t b = b0; b < b1; ++b)
        x = x << 8 | m_D[b];
      x >>= (b1 * 8 - (m_P + width));
      x &= (width == 64 ? ~0ull : (1ull << width) - 1);
      m_P += width;
      int64_t s = (int64_t)x;
      if (x >= 1ull << (width - 1))
        s -= (int64_t)(1ull << width);
      v = s;
      return true;
    }

    uint32_t LsbReversedBits::Read(uint32_t width)
    {
      uint32_t x = 0;
      for (uint32_t i = 0; i < width; ++i)
      {
        const uint64_t p = m_P + i, byte = p >> 3;
        if (byte < m_N && (m_D[m_N - 1 - byte] >> (p & 7) & 1))
          x |= 1u << i;
      }
      m_P += width;
      return x;
    }

    void VbrKeyFrames(uint8_t const* table, size_t bytes, bool flag2, uint32_t n, std::vector<int64_t>& frames, uint64_t& count)
    {
      frames.clear();
      if (flag2)
      {
        count = n;
        for (uint32_t k = 0; k < n; ++k)
          frames.push_back(k);
        return;
      }
      count = 0;
      for (size_t i = 0; i < bytes; i += 2)
        count += table[i];
      if (count != n)
        return;
      int64_t t = 0;
      for (size_t i = 0; i < bytes; ++i)
      {
        const int64_t e = table[i];
        if (i % 2 == 0)
        {
          for (int64_t j = 0; j < e; ++j)
            frames.push_back(t + j);
          t += e - 1;
        }
        else
          t += e + 1;
      }
    }
  }

  // ------------------------------------------------------------------ RAW

  bool Raw(gd::Object const& a, Clip& o, std::string& why)
  {
    o.Clear();
    uint32_t Q, V, F, CQ, CV, CF, N;
    if (!Base(a, o, why) || !GetU32(a, "QuatCount", Q, why) || !GetU32(a, "Vec3Count", V, why) ||
      !GetU32(a, "FloatCount", F, why) || !GetU32(a, "ConstQuatCount", CQ, why) || !GetU32(a, "ConstVec3Count", CV, why) ||
      !GetU32(a, "ConstFloatCount", CF, why) || !GetU32(a, "NumKeys", N, why))
      return false;
    bool cycle = false;
    a.Bool("Cycle", cycle);
    o.Cycle = cycle;
    o.Keys = N;
    o.FloatsDropped = F + CF;
    if (N < 1)
      return Bad(why, "it has no keys");
    if (!KeysFit(N, why))
      return false;
    gd::ArrayView D, C, MI, CI, KT;
    if (!GetArray(a, "Data", "Float", D, why) || !GetArray(a, "ConstData", "Float", C, why) ||
      !GetArray(a, "MappingIndices", "UInt16", MI, why) || !GetArray(a, "ChannelIndices", "UInt16", CI, why) ||
      !GetArray(a, "KeyTimes", "Int16", KT, why))
      return false;
    const uint64_t stride = 4ull * Q + 4ull * V + (F + 3ull) / 4 * 4;
    if (D.Count != (uint64_t)N * stride)
      return Bad(why, Fmt("its data has %u floats, not %u keys x %llu", D.Count, N, (unsigned long long)stride));
    const uint64_t consts = 4ull * CQ + 4ull * CV + CF;
    if (C.Count != consts && C.Count != 4ull * CQ + 4ull * CV + (CF + 3ull) / 4 * 4)
      return Bad(why, Fmt("its constants have %u floats, not %llu", C.Count, (unsigned long long)consts));
    const uint64_t total = (uint64_t)Q + V + F + CQ + CV + CF;
    std::vector<uint8_t> seen((size_t)(MI.Count == total ? total : 0));
    bool perm = MI.Count == total;
    for (uint32_t k = 0; perm && k < MI.Count; ++k)
    {
      const uint16_t m = MI.U16At(k);
      if (m >= total || seen[m])
        perm = false;
      else
        seen[m] = 1;
    }
    if (!perm)
      return Bad(why, Fmt("its channel mapping isn't a permutation of its %llu channels", (unsigned long long)total));
    bool inverse = CI.Count == total;
    for (uint32_t k = 0; inverse && k < MI.Count; ++k)
      if (CI.U16At(MI.U16At(k)) != k)
        inverse = false;
    if (!inverse)
      return Bad(why, "its channel indices aren't the inverse of its mapping");
    if (KT.Count != N)
      return Bad(why, Fmt("it has %u key times for %u keys", KT.Count, N));
    uint32_t largest = 0;
    for (uint32_t k = 0; k < MI.Count; ++k)
      if (MI.U16At(k) + 1u > largest)
        largest = MI.U16At(k) + 1u;
    o.DofsWanted = largest;
    o.DofsExact = false;
    std::vector<int64_t> kt(N);
    for (uint32_t k = 0; k < N; ++k)
    {
      kt[k] = KT.I16At(k);
      if (kt[k] < 0)
        return Bad(why, "it has a negative key time");
    }
    if (!KeyTimesOk(kt.data(), kt.size(), o.EndFrame))
      o.Notes |= NoteKeyOrder;
    o.KeyTimes.resize(N);
    for (uint32_t k = 0; k < N; ++k)
      o.KeyTimes[k] = (uint16_t)kt[k];
    // values
    o.Quats = Q + CQ;
    o.Vecs = V + CV;
    if (!RoomFor(o, (uint64_t)o.Quats * N * 4 + (uint64_t)o.Vecs * N * 3, why))
      return false;
    float* out = o.Values.data();
    const uint32_t base = Q + V + F;
    for (uint32_t k = 0; k < Q; ++k)
    {
      o.Channels.push_back({ MI.U16At(k), KindQuat });
      for (uint32_t n = 0; n < N; ++n)
        for (uint32_t c = 0; c < 4; ++c)
          *out++ = D.F32At((uint32_t)(n * stride + 4 * k + c));
    }
    for (uint32_t j = 0; j < CQ; ++j)
    {
      o.Channels.push_back({ MI.U16At(base + j), KindQuat });
      float v[4];
      for (uint32_t c = 0; c < 4; ++c)
        v[c] = C.F32At(4 * j + c);
      Repeat(out, v, 4, N);
      out += (size_t)N * 4;
    }
    for (uint32_t j = 0; j < V; ++j)
    {
      o.Channels.push_back({ MI.U16At(Q + j), KindVec3 });
      for (uint32_t n = 0; n < N; ++n)
        for (uint32_t c = 0; c < 3; ++c)
          *out++ = D.F32At((uint32_t)(n * stride + 4ull * Q + 4 * j + c));
    }
    for (uint32_t j = 0; j < CV; ++j)
    {
      o.Channels.push_back({ MI.U16At(base + CQ + j), KindVec3 });
      float v[3];
      for (uint32_t c = 0; c < 3; ++c)
        v[c] = C.F32At(4 * CQ + 4 * j + c);
      Repeat(out, v, 3, N);
      out += (size_t)N * 3;
    }
    return Finish(o, 0.01, why);
  }

  // ------------------------------------------------------------------ FRAM

  bool Frame(gd::Object const& a, Clip& o, std::string& why)
  {
    o.Clear();
    uint32_t Q, V, F;
    if (!Base(a, o, why) || !GetU32(a, "QuatCount", Q, why) || !GetU32(a, "Vec3Count", V, why) ||
      !GetU32(a, "FloatCount", F, why))
      return false;
    o.Keys = 1;
    o.FloatsDropped = F;
    gd::ArrayView D;
    if (!GetArray(a, "Data", "Float", D, why))
      return false;
    const uint64_t want = 4ull * Q + 4ull * V + (F + 3ull) / 4 * 4;
    if (D.Count != want)
      return Bad(why, Fmt("its data has %u floats, not %llu", D.Count, (unsigned long long)want));
    const uint64_t total = (uint64_t)Q + V + F;
    if (total > MaxChannels)
      return Bad(why, Fmt("it has %llu channels, more than the tools take (%u)", (unsigned long long)total, MaxChannels));
    o.DofsWanted = (uint32_t)total;
    o.DofsExact = true;
    o.KeyTimes.assign(1, 0);
    o.Quats = Q;
    o.Vecs = V;
    if (!RoomFor(o, (uint64_t)Q * 4 + (uint64_t)V * 3, why))
      return false;
    float* out = o.Values.data();
    for (uint32_t k = 0; k < Q; ++k)
    {
      o.Channels.push_back({ (uint16_t)k, KindQuat });
      for (uint32_t c = 0; c < 4; ++c)
        *out++ = D.F32At(4 * k + c);
    }
    for (uint32_t j = 0; j < V; ++j)
    {
      o.Channels.push_back({ (uint16_t)(Q + j), KindVec3 });
      for (uint32_t c = 0; c < 3; ++c)
        *out++ = D.F32At(4 * Q + 4 * j + c);
    }
    return Finish(o, 0, why);
  }

  // ------------------------------------------------------------------ DCT

  bool Dct(gd::Object const& a, Clip& o, std::string& why)
  {
    o.Clear();
    uint32_t nq, nv, nf, nfv, N, qmb, qms, ca;
    if (!Base(a, o, why) || !GetU32(a, "NumQuats", nq, why) || !GetU32(a, "NumVec3", nv, why) ||
      !GetU32(a, "NumFloat", nf, why) || !GetU32(a, "NumFloatVec", nfv, why) || !GetU32(a, "NumKeys", N, why))
      return false;
    bool cycle = false;
    a.Bool("Cycle", cycle);
    o.Cycle = cycle;
    o.Keys = N;
    o.FloatsDropped = nf;
    const uint64_t ndof = (uint64_t)nq + nv + nfv;
    if (N < 1)
      return Bad(why, "it has no keys");
    if (!KeysFit(N, why))
      return false;
    const uint64_t total = (uint64_t)nq + nv + nf;
    if (total > MaxChannels || (uint64_t)nq + nv > MaxChannels)
      return Bad(why, Fmt("it has %llu channels, more than the tools take (%u)", (unsigned long long)total, MaxChannels));
    // NumFloatVec isn't in the count above: without this a DOF table of millions of float vectors would be walked
    // for every block (hours of work on a damaged bank)
    if (ndof > MaxChannels)
      return Bad(why, Fmt("its DOF table has %llu entries, more than the tools take (%u)", (unsigned long long)ndof, MaxChannels));
    o.DofsWanted = (uint32_t)total;
    o.DofsExact = true;
    gd::ArrayView desc, bps, KT, data, base[4];
    if (!GetArray(a, "DofTableDescBytes", "UInt8", desc, why))
      return false;
    if (desc.Count != ndof)
      return Bad(why, Fmt("its DOF table has %u entries, not %llu", desc.Count, (unsigned long long)ndof));
    static char const* const baseNames[4] = { "DeltaBaseX", "DeltaBaseY", "DeltaBaseZ", "DeltaBaseW" };
    for (int c = 0; c < 4; ++c)
    {
      if (!GetArray(a, baseNames[c], "Int16", base[c], why))
        return false;
      if (base[c].Count != ndof)
        return Bad(why, Fmt("its %s has %u entries, not %llu", baseNames[c], base[c].Count, (unsigned long long)ndof));
    }
    std::vector<uint32_t> cnt((size_t)ndof), off((size_t)ndof);
    uint64_t cntSum = 0;
    for (uint32_t i = 0; i < ndof; ++i)
    {
      cnt[i] = desc.U8At(i) >> 4 & 15;
      // a DOF has at most 8 coefficient vectors (co[0..7]); the nibble can say up to 15 (ref_dump fails those too)
      if (cnt[i] > 8)
        return Bad(why, Fmt("its DOF table gives DOF %u %u coefficients, more than 8", i, cnt[i]));
      off[i] = (uint32_t)cntSum;
      cntSum += cnt[i];
    }
    if (!GetArray(a, "BitsPerSubblock", "UInt16", bps, why))
      return false;
    if (bps.Count != cntSum)
      return Bad(why, Fmt("its BitsPerSubblock has %u entries, not %llu", bps.Count, (unsigned long long)cntSum));
    if (!GetArray(a, "KeyTimes", "UInt16", KT, why))
      return false;
    if (KT.Count != N)
      return Bad(why, Fmt("it has %u key times for %u keys", KT.Count, N));
    std::vector<int64_t> kt(N);
    for (uint32_t k = 0; k < N; ++k)
      kt[k] = KT.U16At(k);
    if (!KeyTimesOk(kt.data(), kt.size(), o.EndFrame))
      return Bad(why, Fmt("its key times don't start at 0, rise and end on frame %u", (unsigned)o.EndFrame));
    o.KeyTimes.resize(N);
    for (uint32_t k = 0; k < N; ++k)
      o.KeyTimes[k] = (uint16_t)kt[k];
    if (!GetU32(a, "QuantizeMultBlock", qmb, why) || !GetU32(a, "QuantizeMultSubblock", qms, why) ||
      !GetU32(a, "CatchAllBitCount", ca, why) || !GetArray(a, "Data", "UInt8", data, why))
      return false;
    if (qmb == 0)
      return Bad(why, "its QuantizeMultBlock is 0");
    // the widths: x bits 12-15, y 8-11, z 4-7, w 0-3; 15 -> CatchAllBitCount
    std::vector<uint8_t> widths((size_t)cntSum * 4);
    for (uint64_t s = 0; s < cntSum; ++s)
    {
      const uint16_t wd = bps.U16At((uint32_t)s);
      for (int c = 0; c < 4; ++c)
      {
        uint32_t w = wd >> (12 - 4 * c) & 15;
        if (w == 15)
          w = ca;
        if (w > 32)
          return Bad(why, Fmt("its catch-all width (%u bits) is more than the tools read (32)", w));
        widths[(size_t)s * 4 + c] = (uint8_t)w;
      }
    }
    Tables const& T = Tab();
    double mult[8];
    for (int k = 0; k < 8; ++k)
      mult[k] = ((double)qms * 0.1 * k + 1.0) / (double)qmb;
    o.Quats = nq;
    o.Vecs = nv;
    if (!RoomFor(o, (uint64_t)nq * N * 4 + (uint64_t)nv * N * 3, why))
      return false;
    for (uint32_t i = 0; i < nq; ++i)
      o.Channels.push_back({ (uint16_t)i, KindQuat });
    for (uint32_t j = 0; j < nv; ++j)
      o.Channels.push_back({ (uint16_t)(nq + j), KindVec3 });
    detail::MsbBits br(data.Data, data.Count);
    const uint32_t blocks = (N + 7) / 8;
    float* const vq = o.Values.data();
    float* const vv = vq + (size_t)nq * N * 4;
    for (uint32_t b = 0; b < blocks; ++b)
      for (uint32_t i = 0; i < ndof; ++i)
      {
        // DOF i's coefficient vectors co[0..7][x y z w] for block b (its bits follow DOF i - 1's)
        int64_t ci[32] = {};
        for (uint32_t k = 0; k < cnt[i]; ++k)
        {
          if (b == 0 && k == 0)
            continue;
          uint8_t const* w4 = &widths[((size_t)off[i] + k) * 4];
          for (int c = 0; c < 4; ++c)
            if (!br.Read(w4[c], ci[k * 4 + c]))
              return Bad(why, Fmt("its bit stream runs past its %u bytes", data.Count));
        }
        for (int c = 0; c < 4; ++c)
          ci[c] += base[c].I16At(i);
        if (i >= nq + nv)
          continue;                     // a float vector: read, then dropped
        // value[8b + n][c] = sum over k of (co[k][c] T[n][k]) mult[k], in double, k in order (a zero coefficient
        // adds nothing: the sum never holds -0, so it is left out)
        for (uint32_t n = 0; n < 8; ++n)
        {
          const uint32_t key = 8 * b + n;
          if (key >= N)
            break;
          for (int c = 0; c < (i < nq ? 4 : 3); ++c)
          {
            double acc = 0.0;
            for (int k = 0; k < 8; ++k)
              if (ci[k * 4 + c])
                acc = acc + ((double)ci[k * 4 + c] * T.Dct[n][k]) * mult[k];
            if (i < nq)
              vq[((size_t)i * N + key) * 4 + c] = (float)acc;
            else
              vv[((size_t)(i - nq) * N + key) * 3 + c] = (float)acc;
          }
        }
      }
    return Finish(o, 0.05, why);
  }

  // ------------------------------------------------------------------ VBR

  namespace
  {
    struct Curve { uint32_t Column; uint32_t Points; uint8_t const* P; };   // P: v0, len0, v1, ..., v(n-1)

    // an offset section: u8 count; per curve u8 column skip (cumulative), u8 n, 2n - 1 bytes
    bool Curves(uint8_t const* s, uint32_t bytes, uint32_t col0, uint32_t columns, std::vector<Curve>& out, std::string& why)
    {
      out.clear();
      if (bytes == 0)
        return true;
      const uint32_t count = s[0];
      uint32_t p = 1, col = 0;
      for (uint32_t c = 0; c < count; ++c)
      {
        if (p + 2 > bytes)
          return Bad(why, Fmt("its offset curves run past their %u bytes", bytes));
        col += s[p];
        const uint32_t n = s[p + 1];
        p += 2;
        if (n == 0)
          return Bad(why, "an offset curve has no points");
        if (p + 2 * n - 1 > bytes)
          return Bad(why, Fmt("its offset curves run past their %u bytes", bytes));
        if (col0 + col >= columns)
          return Bad(why, Fmt("an offset curve points past its %u columns", columns));
        out.push_back({ col0 + col, n, s + p });
        p += 2 * n - 1;
      }
      return true;
    }

    int Sb(uint8_t x) { return x > 127 ? (int)x - 256 : (int)x; }

    // 0x142AFB020 / 0x142AFADF0 as vbr.py ports them: rows [8][r15] of block blk (with the end-aligned last block's
    // key offset r)
    void ApplyCurves(std::vector<Curve> const& curves, double scale, uint32_t blk, uint32_t r, double* rows, uint32_t r15)
    {
      const double sc = scale / 127.0;
      for (Curve const& cv : curves)
      {
        const uint32_t n = cv.Points;
        uint8_t const* pts = cv.P;
        uint32_t j = 0;
        int64_t rem = blk;
        if (!((int64_t)blk < (n > 1 ? (int64_t)pts[1] : 0)))
        {
          while (j < n - 1)
          {
            rem -= pts[2 * j + 1];
            j += 1;
            if (!(j < n - 1 && rem >= (int64_t)pts[2 * j + 1]))
              break;
          }
        }
        if (j == n - 1)
        {
          const double val = Sb(pts[2 * j]) * sc;
          for (uint32_t row = 0; row < 8; ++row)
            rows[(size_t)row * r15 + cv.Column] += val;
        }
        else
        {
          const double av = Sb(pts[2 * j]) * sc, bv = Sb(pts[2 * j + 2]) * sc;
          const double slope = (bv - av) / (double)(pts[2 * j + 1] * 8);
          double x = (double)((int64_t)r + rem * 8) * slope + av;
          for (uint32_t row = 0; row < 8; ++row)
          {
            rows[(size_t)row * r15 + cv.Column] += x;
            x += slope;
          }
        }
      }
    }
  }

  bool Vbr(gd::Object const& a, Clip& o, std::string& why)
  {
    o.Clear();
    uint32_t Q, V, F, CQ, CV, CF, KTS, N, CCM, CPS, VOS, FOS, Flags;
    float dctF, voScale, foScale, mins[4], maxs[4];
    static char const* const minNames[4] = { "QuatMin", "TrajMin", "Vec3Min", "FloatMin" };
    static char const* const maxNames[4] = { "QuatMax", "TrajMax", "Vec3Max", "FloatMax" };
    if (!Base(a, o, why) || !GetU32(a, "QuaternionCount", Q, why) || !GetU32(a, "Vector3Count", V, why) ||
      !GetU32(a, "FloatCount", F, why) || !GetU32(a, "ConstQuaternionCount", CQ, why) ||
      !GetU32(a, "ConstVector3Count", CV, why) || !GetU32(a, "ConstFloatCount", CF, why) ||
      !GetU32(a, "KeyTimeSize", KTS, why) || !GetU32(a, "NumKeys", N, why) || !GetU32(a, "ConstChanMapSize", CCM, why) ||
      !GetU32(a, "ConstPaletteSize", CPS, why) || !GetU32(a, "VectorOffsetSize", VOS, why) ||
      !GetU32(a, "FloatOffsetSize", FOS, why) || !GetU32(a, "Flags", Flags, why) || !GetF32(a, "Dct", dctF, why) ||
      !GetF32(a, "VectorOffsetScale", voScale, why) || !GetF32(a, "FloatOffsetScale", foScale, why))
      return false;
    for (int r = 0; r < 4; ++r)
      if (!GetF32(a, minNames[r], mins[r], why) || !GetF32(a, maxNames[r], maxs[r], why))
        return false;
    o.Keys = N;
    o.FloatsDropped = F + CF;
    if (N < 1)
      return Bad(why, "it has no keys");
    if (!KeysFit(N, why))
      return false;
    gd::ArrayView D, P, BS;
    if (!GetArray(a, "Data", "UInt8", D, why) || !GetArray(a, "ConstantPalette", "Float", P, why) ||
      !GetArray(a, "FrameBlockSizes", "UInt16", BS, why))
      return false;
    // the Data sections: key times, constants (1 byte a scalar), ConstChanMap, widths (4 bytes an animated scalar),
    // vector offsets, float offsets, then the frame blocks
    const uint64_t sConst = KTS, nConst = 4ull * CQ + 3ull * CV + CF, sCcm = sConst + nConst, sWidths = sCcm + CCM;
    const uint64_t nch = 4ull * Q + 3ull * V + F, sVoff = sWidths + 4 * nch, sFoff = sVoff + VOS, sBlocks = sFoff + FOS;
    const uint32_t blocks = (N + 7) / 8;
    uint64_t blockBytes = 0;
    for (uint32_t b = 0; b < BS.Count; ++b)
      blockBytes += BS.U16At(b);
    if (sBlocks + blockBytes != D.Count || BS.Count != blocks)
      return Bad(why, Fmt("its data sections don't add up to its %u bytes", D.Count));
    const uint64_t total = (uint64_t)Q + V + F + CQ + CV + CF;
    if (total > MaxChannels)
      return Bad(why, Fmt("it has %llu channels, more than the tools take (%u)", (unsigned long long)total, MaxChannels));
    o.DofsWanted = (uint32_t)total;
    o.DofsExact = true;
    uint8_t const* d = D.Data;
    // key frames
    std::vector<int64_t> kf;
    uint64_t kcount = 0;
    detail::VbrKeyFrames(d, KTS, (Flags & 2) != 0, N, kf, kcount);
    if (kcount != N)
      return Bad(why, Fmt("its key table gives %llu keys, not %u", (unsigned long long)kcount, N));
    if (!KeyTimesOk(kf.data(), kf.size(), o.EndFrame))
      return Bad(why, Fmt("its key times don't start at 0, rise and end on frame %u", (unsigned)o.EndFrame));
    o.KeyTimes.resize(N);
    for (uint32_t k = 0; k < N; ++k)
      o.KeyTimes[k] = (uint16_t)kf[k];
    // the channel order: ConstChanMap runs (animated, constant, animated, ...), each tested twice before a channel
    const uint32_t na = Q + V + F, nc = CQ + CV + CF;
    std::vector<uint32_t> an, cn;
    if (Flags & 8)
    {
      for (uint32_t j = 0; j < na; ++j)
        an.push_back(j);
      if (nc)
        return Bad(why, "constants with flag 8 aren't read");
    }
    else
    {
      uint8_t const* m = d + sCcm;
      auto walk = [&](uint32_t entry, uint32_t count, uint64_t slot, std::vector<uint32_t>& out) -> bool
      {
        uint32_t e = entry, run = 0;
        for (uint32_t c = 0; c < count; ++c)
        {
          for (int twice = 0; twice < 2; ++twice)
          {
            if (e >= CCM)
              return false;
            if (run >= m[e])
            {
              if (e + 1 >= CCM)
                return false;
              slot += m[e + 1];
              e += 2;
              run = 0;
            }
          }
          if (slot > 0xFFFFFFFFull)
            return false;
          out.push_back((uint32_t)slot);
          ++run;
          ++slot;
        }
        return true;
      };
      if (!walk(0, na, 0, an) || !walk(1, nc, CCM ? m[0] : 0, cn))
        return Bad(why, "its channel map runs past its end");
    }
    {
      std::vector<uint8_t> used((size_t)total);
      bool once = an.size() + cn.size() == total;
      for (uint32_t s : an)
        if (once && (s >= total || used[s]++))
          once = false;
      for (uint32_t s : cn)
        if (once && (s >= total || used[s]++))
          once = false;
      if (!once)
        return Bad(why, "its channel map doesn't use every DOF once");
    }
    for (uint64_t i = 0; i < nConst; ++i)
    {
      const uint8_t ix = d[sConst + i];
      if (CPS && ix >= CPS)
        return Bad(why, Fmt("a constant points past its %u palette entries", CPS));
      if (CPS && ix >= P.Count)
        return Bad(why, Fmt("a constant points past its palette's %u values", P.Count));
    }
    // values
    const uint32_t r15 = 4 * Q + 4 * V + (F + 3) / 4 * 4;
    o.Quats = Q + CQ;
    o.Vecs = V + CV;
    if (!RoomFor(o, (uint64_t)o.Quats * N * 4 + (uint64_t)o.Vecs * N * 3, why))
      return false;
    float* const vq = o.Values.data();                       // animated quats, then constant quats
    float* const vv = vq + (size_t)o.Quats * N * 4;          // animated vec3s, then constant vec3s
    if (nch > 0)
    {
      Tables const& T = Tab();
      std::vector<Curve> vcurves, fcurves;
      if (!Curves(d + sVoff, VOS, 4 * Q, r15, vcurves, why) || !Curves(d + sFoff, FOS, 4 * (Q + V), r15, fcurves, why))
        return false;
      const double dct = dctF, rcp32768 = 1.0 / 32768.0;
      std::vector<int32_t> tmp((size_t)r15 * 8);
      std::vector<double> rows((size_t)8 * r15);
      uint64_t at = sBlocks;
      const uint32_t last0 = N - N % 8;
      const bool flags4 = (Flags & 4) != 0;
      // The scalars with any coefficient, and their place in tmp ([group][k][lane]): a width word of 0 reads no bits
      // and leaves its slot 0. Only the quat and vec3 groups (g < Q + V) are cleared and dequantised: the float
      // groups are dropped (walking them all cost about 1 ms a block on a clip of 60,000 floats). Same values.
      struct Scalar { uint32_t W; size_t At; };
      std::vector<Scalar> scalars;
      {
        uint8_t const* W = d + sWidths;
        for (uint32_t i = 0; i < nch; ++i)
        {
          const uint32_t w32 = (uint32_t)W[4 * i] | (uint32_t)W[4 * i + 1] << 8 | (uint32_t)W[4 * i + 2] << 16 |
            (uint32_t)W[4 * i + 3] << 24;
          if (!w32)
            continue;
          uint32_t s;
          if (i < 4 * Q)
            s = i;
          else if (i < 4 * Q + 3 * V)
            s = i + (i - 4 * Q) / 3;
          else
            s = i + V;
          scalars.push_back({ w32, (size_t)(s >> 2) * 32 + (s & 3) });
        }
      }
      const uint32_t playedGroups = Q + V;
      for (uint32_t b = 0; b < blocks; ++b)
      {
        const uint32_t size = BS.U16At(b);
        uint8_t const* raw = d + at;
        at += size;
        if (size < 3)
          return Bad(why, Fmt("its block %u is %u bytes, under its 3-byte header", b, size));
        // unpack (0x142AFB180): per scalar, presence bits, sign bits, then magnitudes, from the reversed body
        detail::LsbReversedBits br(raw + 3, size - 3);
        std::fill(tmp.begin(), tmp.begin() + (size_t)playedGroups * 32, 0);
        for (Scalar const& x : scalars)
        {
          uint32_t nk[8], pr[8], sg[8], mg[8];
          for (int k = 0; k < 8; ++k)
            nk[k] = x.W >> (4 * k) & 15;
          for (int k = 0; k < 8; ++k)
            pr[k] = nk[k] ? br.Read(1) : 0;
          for (int k = 0; k < 8; ++k)
            sg[k] = pr[k] ? br.Read(1) : 0;
          for (int k = 0; k < 8; ++k)
            mg[k] = pr[k] ? br.Read(nk[k]) : 0;
          for (int k = 0; k < 8; ++k)
            if (pr[k])
              tmp[x.At + 4 * k] = sg[k] ? (int32_t)mg[k] : -(int32_t)mg[k];
        }
        const int64_t slack = (int64_t)br.Bits() - (int64_t)br.Used();
        if (slack < 0 || slack > 7)
          return Bad(why, Fmt("its block %u leaves %lld bits unused (not 0-7)", b, (long long)slack));
        // dequantise (0x142B05040)
        double qt[3][8];
        for (int h = 0; h < 3; ++h)
        {
          const double sc = (raw[h] + 1.0) * 0.2 * dct;
          for (int k = 0; k < 8; ++k)
            qt[h][k] = (T.Ln[k] * sc + 1.0) * dct * rcp32768;
        }
        for (uint32_t g = 0; g < playedGroups; ++g)
        {
          double const* tabs[4];
          if (g < Q)
            tabs[0] = tabs[1] = tabs[2] = tabs[3] = qt[0];
          else if (g == Q)
            tabs[0] = tabs[1] = tabs[2] = tabs[3] = qt[1];
          else if (g == Q + 1)
          {
            tabs[0] = qt[1];
            tabs[1] = tabs[2] = tabs[3] = qt[2];
          }
          else
            tabs[0] = tabs[1] = tabs[2] = tabs[3] = qt[2];
          int r;
          if (g < Q)
            r = 0;
          else if (g == Q && V)
            r = 1;
          else if (g < Q + V)
            r = 2;
          else
            r = 3;
          const double mn = mins[r], rg = (double)maxs[r] - (double)mins[r];
          for (uint32_t lane = 0; lane < 4; ++lane)
          {
            double c[8];
            for (int k = 0; k < 8; ++k)
              c[k] = tmp[(size_t)g * 32 + k * 4 + lane] * tabs[lane][k];
            for (uint32_t n = 0; n < 8; ++n)
            {
              double x = 0.5;
              for (int k = 0; k < 8; ++k)
                x += c[k] * T.Vbr[n][k];
              rows[(size_t)n * r15 + g * 4 + lane] = x * rg + mn;
            }
          }
        }
        // offset curves for this block (the end-aligned last block: block - 1, key offset N & 7); float curves
        // only touch float columns, which are dropped
        uint32_t blk = b, r = 0;
        if (blk != 0 && blk == N >> 3)
        {
          r = N & 7;
          blk -= 1;
        }
        if (VOS)
          ApplyCurves(vcurves, voScale, blk, r, rows.data(), r15);
        // the keys this block gives
        for (uint32_t key = 8 * b; key < N && key < 8 * b + 8; ++key)
        {
          const uint32_t row = key >= last0 && (key > 7 || !flags4) ? key - N + 8 : key & 7;
          double const* rv = &rows[(size_t)row * r15];
          for (uint32_t q = 0; q < Q; ++q)
            for (uint32_t c = 0; c < 4; ++c)
              vq[((size_t)q * N + key) * 4 + c] = (float)rv[4 * q + c];
          for (uint32_t j = 0; j < V; ++j)
            for (uint32_t c = 0; c < 3; ++c)
              vv[((size_t)j * N + key) * 3 + c] = (float)rv[4 * Q + 4 * j + c];
        }
      }
    }
    // constants (Flags & 8 clear): (ConstPaletteSize ? Palette[byte] : byte / 255) (max - min) + min
    auto constant = [&](uint8_t ix, int r) -> double
    {
      const double mn = mins[r], rg = (double)maxs[r] - mn;
      return (CPS ? (double)P.F32At(ix) : ix / 255.0) * rg + mn;
    };
    uint64_t p = sConst;
    for (uint32_t j = 0; j < CQ; ++j)
    {
      float v[4];
      for (int c = 0; c < 4; ++c)
        v[c] = (float)constant(d[p + c], 0);
      p += 4;
      Repeat(vq + ((size_t)(Q + j) * N) * 4, v, 4, N);
    }
    for (uint32_t j = 0; j < CV; ++j)
    {
      float v[3];
      for (int c = 0; c < 3; ++c)
        v[c] = (float)constant(d[p + c], 2);
      p += 3;
      Repeat(vv + ((size_t)(V + j) * N) * 3, v, 3, N);
    }
    for (uint32_t k = 0; k < Q; ++k)
      o.Channels.push_back({ (uint16_t)an[k], KindQuat });
    for (uint32_t j = 0; j < CQ; ++j)
      o.Channels.push_back({ (uint16_t)cn[j], KindQuat });
    for (uint32_t j = 0; j < V; ++j)
      o.Channels.push_back({ (uint16_t)an[Q + j], KindVec3 });
    for (uint32_t j = 0; j < CV; ++j)
      o.Channels.push_back({ (uint16_t)cn[CQ + j], KindVec3 });
    return Finish(o, 0.05, why);
  }

  bool Any(gd::Object const& a, Clip& o, std::string& why)
  {
    char const* t = a.TypeName();
    if (strcmp(t, "RawAnimationAsset") == 0)
      return Raw(a, o, why);
    if (strcmp(t, "FrameAnimationAsset") == 0)
      return Frame(a, o, why);
    if (strcmp(t, "DctAnimationAsset") == 0)
      return Dct(a, o, why);
    if (strcmp(t, "VbrAnimationAsset") == 0)
      return Vbr(a, o, why);
    o.Clear();
    if (strcmp(t, "CurveAnimationAsset") == 0)
      return Bad(why, "clips stored as curves aren't read yet");
    return Bad(why, Fmt("a %s isn't a clip the tools read", t));
  }
}
