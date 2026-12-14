// GameVoicesHelper: SPS streams, EA-XAS v1, EALayer3 v2 (Audio.h)
#include "Audio.h"
#include <cstring>

namespace audio
{
  namespace
  {
    uint32_t Be24(uint8_t const* p) { return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2]; }
    uint32_t Be32(uint8_t const* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
    std::string Num(uint64_t v) { return std::to_string((unsigned long long)v); }

    // floor(v / 2^s) for any sign (numpy's >> on int64)
    int64_t Asr(int64_t v, int s) { return v >= 0 ? v >> s : ~((~v) >> s); }

    const int64_t Coef1[4] = { 0, 240, 460, 392 };
    const int64_t Coef2[4] = { 0, 0, -208, -220 };
    const size_t XasFrame = 0x4C;

    // One channel's 0x4C-byte frame: 4 sub-frames of 32 samples (a 4-byte header each, then 15 rows of 4 bytes, one
    // byte of each row per sub-frame: its high nibble, then its low)
    bool XasFrameOf(uint8_t const* f, int16_t* out, std::string& why)
    {
      for (int s = 0; s < 4; ++s)
      {
        uint32_t a = f[s * 4] | (f[s * 4 + 1] << 8), b = f[s * 4 + 2] | (f[s * 4 + 3] << 8);
        uint32_t ci = a & 0x0F;
        if (ci > 3)
        {
          why = "an XAS frame has a coefficient index past 3";
          return false;
        }
        int sh = 20 - (int)(b & 0x0F);
        int64_t o[32];
        o[0] = (int16_t)(uint16_t)(a & 0xFFF0);
        o[1] = (int16_t)(uint16_t)(b & 0xFFF0);
        for (int k = 0; k < 30; ++k)
        {
          uint8_t byte = f[16 + (k / 2) * 4 + s];
          int nib = (k % 2 == 0) ? (byte >> 4) : (byte & 0x0F);
          if (nib >= 8)
            nib -= 16;
          int64_t level = (int64_t)nib * ((int64_t)1 << sh);
          int64_t pred = o[k + 1] * Coef1[ci] + o[k] * Coef2[ci];
          int64_t v = Asr(level + pred + 0x80, 8);
          o[k + 2] = v < -32768 ? -32768 : v > 32767 ? 32767 : v;
        }
        for (int k = 0; k < 32; ++k)
          out[s * 32 + k] = (int16_t)o[k];
      }
      return true;
    }

    class Bits
    {
    public:
      Bits(uint8_t const* d, size_t n) : m_D(d), m_N(n) {}
      bool R(int n, uint32_t& v)
      {
        v = 0;
        if ((uint64_t)m_P + n > (uint64_t)m_N * 8)
          return false;
        for (int i = 0; i < n; ++i, ++m_P)
          v = (v << 1) | ((m_D[m_P >> 3] >> (7 - (m_P & 7))) & 1);
        return true;
      }
      size_t P() const { return m_P; }
    private:
      uint8_t const* m_D;
      size_t m_N, m_P = 0;
    };

    class WBits
    {
    public:
      void W(int n, uint32_t v)
      {
        for (int i = n - 1; i >= 0; --i)
        {
          if (m_N % 8 == 0)
            B.push_back(0);
          if ((v >> i) & 1)
            B.back() |= (uint8_t)(0x80 >> (m_N % 8));
          ++m_N;
        }
      }
      // n bits of src starting at bit at (MSB first)
      void Copy(uint8_t const* src, size_t at, size_t n)
      {
        for (size_t i = 0; i < n; ++i, ++at)
          W(1, (src[at >> 3] >> (7 - (at & 7))) & 1);
      }
      size_t Count() const { return m_N; }
      std::vector<uint8_t> B;
    private:
      size_t m_N = 0;
    };

    struct Side { uint32_t Part23, Mid32, Last; };
    struct Granule
    {
      uint32_t Vi = 0, Sri = 0, Cm = 0, Me = 0, Gi = 0, Ch = 0, Rate = 0;
      uint32_t Scfsi[2] = { 0, 0 };
      Side Sides[2] = {};
      size_t DataBit = 0;          // the main data's first bit in Payload
      uint8_t const* Payload = nullptr;
    };
    struct Frame
    {
      uint32_t Ext = 0, Stereo = 0, Size = 0, Mode = 0, Offs = 0, Pcm = 0, Common = 0, Ch = 0;
      bool HasG = false;
      Granule G;
      uint8_t const* PcmBytes = nullptr;
    };

    const uint32_t Rates[4][3] = { { 11025, 12000, 8000 }, { 0, 0, 0 }, { 22050, 24000, 16000 }, { 44100, 48000, 32000 } };

    bool ParseFrame(uint8_t const* p, size_t n, Frame& f, std::string& why)
    {
      Bits b(p, n);
      uint32_t res;
      auto bad = [&](char const* w) { why = std::string("an EALayer3 frame ") + w; return false; };
      if (!b.R(1, f.Ext) || !b.R(1, f.Stereo) || !b.R(2, res) || !b.R(12, f.Size))
        return bad("ends inside its header");
      uint32_t pre = 2;
      if (f.Ext)
      {
        if (!b.R(2, f.Mode) || !b.R(10, f.Offs) || !b.R(10, f.Pcm) || !b.R(10, f.Common))
          return bad("ends inside its extended header");
        pre += 4;
      }
      f.HasG = !f.Ext || f.Common != 0;
      if (f.HasG)
      {
        Granule& g = f.G;
        size_t st = b.P();
        if (!b.R(2, g.Vi) || !b.R(2, g.Sri) || !b.R(2, g.Cm) || !b.R(2, g.Me) || !b.R(1, g.Gi))
          return bad("ends inside its granule's header");
        g.Ch = g.Cm == 3 ? 1 : 2;
        bool mpeg1 = g.Vi == 3;
        for (uint32_t c = 0; c < g.Ch; ++c)
          if (mpeg1 && g.Gi == 1 && !b.R(4, g.Scfsi[c]))
            return bad("ends inside its scale factor flags");
        uint64_t mainBits = 0;
        for (uint32_t c = 0; c < g.Ch; ++c)
        {
          Side& s = g.Sides[c];
          if (!b.R(12, s.Part23) || !b.R(32, s.Mid32) || !b.R(mpeg1 ? 15 : 16, s.Last))
            return bad("ends inside its side information");
          mainBits += s.Part23;
        }
        g.DataBit = b.P();
        uint64_t nbits = (b.P() - st) + mainBits;
        uint32_t common = (uint32_t)((nbits + 7) / 8);
        if (f.Ext && common != f.Common)
          return bad("says another common size than its granule holds");
        f.Common = common;
        if (g.Vi == 1 || g.Sri > 2)
          return bad("has an MPEG version or rate index that doesn't exist");
        g.Rate = Rates[g.Vi][g.Sri];
        g.Payload = p;
      }
      f.Ch = f.HasG ? f.G.Ch : (f.Stereo ? 2 : 1);
      uint64_t total = (uint64_t)pre + f.Common + (uint64_t)f.Pcm * 2 * f.Ch;
      if (total != f.Size)
        return bad("isn't the size it says");
      if (f.Size > n)
        return bad("runs past its block");
      f.PcmBytes = p + pre + f.Common;
      return true;
    }

    // The granule's main data, all channels in order, appended to w
    void MainBits(Granule const& g, WBits& w)
    {
      if (!g.Payload)
        return;
      size_t n = 0;
      for (uint32_t c = 0; c < g.Ch; ++c)
        n += g.Sides[c].Part23;
      w.Copy(g.Payload, g.DataBit, n);
    }
  }

  char const* CodecName(uint32_t codec)
  {
    static char const* const names[16] = { "none", "reserved", "pcm16be", "eaxma", "xas1", "ealayer3v1", "ealayer3v2pcm",
      "ealayer3v2spike", "gcadpcm", "easpeex", "eatrax", "eamp3", "eaopus", "eaatrac9", "eaopusm", "eaopusmu" };
    return codec < 16 ? names[codec] : "?";
  }

  int SpsScan::Step(uint8_t const* d, size_t n, std::string& why)
  {
    if (!m_Head)
    {
      if (n < 4)
        return 0;
      if (d[0] != 0x48)
      {
        why = "no stream header (0x48) where the line's sound starts";
        return -1;
      }
      uint32_t hsz = Be24(d + 1);
      if (hsz < 12)
      {
        why = "the stream's header is shorter than 12 bytes";
        return -1;
      }
      m_P = hsz;
      m_Head = true;
    }
    while (m_P + 4 <= n)
    {
      uint8_t id = d[m_P];
      uint32_t size = Be24(d + m_P + 1);
      if (id == 0x45)
      {
        End = m_P + 4;
        return 1;
      }
      if (id != 0x44)
      {
        why = "a stream block of an unknown kind (0x" + std::string(1, "0123456789ABCDEF"[id >> 4]) +
          std::string(1, "0123456789ABCDEF"[id & 15]) + ")";
        return -1;
      }
      if (size < 8)
      {
        why = "a stream data block shorter than its own header";
        return -1;
      }
      m_P += size;
    }
    return 0;
  }

  bool ParseSps(uint8_t const* d, size_t n, SpsHeader& h, std::vector<SpsBlock>& blocks, std::string& why)
  {
    blocks.clear();
    SpsScan scan;
    int r = scan.Step(d, n, why);
    if (r < 0)
      return false;
    if (r == 0)
    {
      why = "the stream ends before its end block";
      return false;
    }
    h = SpsHeader();
    uint32_t h1 = Be32(d + 4), h2 = Be32(d + 8);
    h.HeaderBytes = Be24(d + 1);
    h.Version = h1 >> 28;
    h.Codec = (h1 >> 24) & 15;
    h.Channels = ((h1 >> 18) & 63) + 1;
    h.Rate = h1 & 0x3FFFF;
    h.Type = h2 >> 30;
    h.Loop = (h2 >> 29) & 1;
    h.Samples = h2 & 0x1FFFFFFF;
    size_t p = h.HeaderBytes;
    while (d[p] == 0x44)
    {
      uint32_t size = Be24(d + p + 1);
      blocks.push_back(SpsBlock{ Be32(d + p + 4), p + 8, (size_t)size - 8 });
      p += size;
    }
    return true;
  }

  bool DecodeXas(SpsHeader const& h, uint8_t const* d, std::vector<SpsBlock> const& blocks, std::vector<int16_t>& pcm,
    std::string& why)
  {
    pcm.clear();
    uint32_t ch = h.Channels;
    if (ch == 0 || ch > 8)
    {
      why = "the stream says " + Num(ch) + " channels";
      return false;
    }
    std::vector<int16_t> one;
    for (SpsBlock const& b : blocks)
    {
      uint64_t nf = (b.Samples + 127ull) / 128;
      uint64_t need = nf * XasFrame * ch;
      if (b.Bytes < need)
      {
        why = "an XAS block is short: " + Num(b.Bytes) + " < " + Num(need) + " bytes";
        return false;
      }
      size_t base = pcm.size();
      pcm.resize(base + (size_t)b.Samples * ch);
      one.resize((size_t)nf * 128);
      for (uint32_t c = 0; c < ch; ++c)
      {
        for (uint64_t f = 0; f < nf; ++f)
          if (!XasFrameOf(d + b.At + (f * ch + c) * XasFrame, one.data() + f * 128, why))
            return false;
        for (uint32_t t = 0; t < b.Samples; ++t)
          pcm[base + (size_t)t * ch + c] = one[t];
      }
    }
    uint64_t have = pcm.size() / ch;
    if (have < h.Samples)
    {
      why = "the stream's blocks hold " + Num(have) + " samples, its header says " + Num(h.Samples);
      return false;
    }
    pcm.resize((size_t)h.Samples * ch);
    return true;
  }

  bool RebuildEal3(SpsHeader const& h, uint8_t const* d, std::vector<SpsBlock> const& blocks, std::vector<uint8_t>& mp3,
    std::vector<int16_t>& stored, Eal3Stats& st, std::string& why)
  {
    mp3.clear();
    stored.clear();
    st = Eal3Stats();
    std::vector<Frame> frames;
    for (SpsBlock const& b : blocks)
    {
      size_t o = 0;
      while (o < b.Bytes)
      {
        Frame f;
        if (!ParseFrame(d + b.At + o, b.Bytes - o, f, why))
          return false;
        if (f.Size == 0)
        {
          why = "an EALayer3 frame of 0 bytes";
          return false;
        }
        frames.push_back(f);
        o += f.Size;
      }
    }
    st.Frames = (uint32_t)frames.size();
    bool sawNoPcm = false;
    for (Frame const& f : frames)
    {
      if (f.Pcm)
      {
        ++st.PcmFrames;
        st.PcmSamples += f.Pcm;
        if (sawNoPcm)
          st.PcmFirst = false;
        // (big-endian 16-bit, interleaved)
        for (uint32_t k = 0; k < f.Pcm * f.Ch; ++k)
          stored.push_back((int16_t)(uint16_t)((f.PcmBytes[2 * k] << 8) | f.PcmBytes[2 * k + 1]));
      }
      else
        sawNoPcm = true;
      if (f.Ext && (f.Mode != 0 || f.Offs != 0))
        st.ModesZero = false;
    }
    std::vector<Granule> gr;
    for (Frame const& f : frames)
      if (f.HasG)
        gr.push_back(f.G);
    st.Granules = (uint32_t)gr.size();
    if (gr.empty())
    {
      why = "the stream holds no MPEG granules";
      return false;
    }
    if (gr.size() % 2)
    {
      // (a last lone granule 0: paired with a silent granule 1 of no main data; the output is cut to the header's samples)
      Granule silent = gr.back();
      silent.Gi = 1;
      silent.Scfsi[0] = silent.Scfsi[1] = 0;
      silent.Sides[0] = silent.Sides[1] = Side{ 0, 0, 0 };
      silent.DataBit = 0;
      silent.Payload = nullptr;
      gr.push_back(silent);
    }
    Granule const& g0 = gr[0];
    if (g0.Vi != 3)
    {
      why = "the stream's granules aren't MPEG-1";
      return false;
    }
    for (Granule const& g : gr)
      if (g.Vi != g0.Vi || g.Sri != g0.Sri || g.Ch != g0.Ch)
      {
        why = "the stream's granules change version, rate or channels";
        return false;
      }
    uint32_t ch = g0.Ch, rate = g0.Rate;
    if (ch != h.Channels || rate != h.Rate)
    {
      why = "the stream's granules aren't its header's rate and channels";
      return false;
    }
    size_t fsize = 144 * 320000 / rate, side = ch == 2 ? 32 : 17, slot = fsize - 4 - side;
    size_t frameCount = gr.size() / 2;
    std::vector<uint8_t> space;
    std::vector<std::vector<uint8_t>> headers;
    size_t endPrev = 0;
    for (size_t k = 0; k < frameCount; ++k)
    {
      Granule const& a = gr[2 * k];
      Granule const& c = gr[2 * k + 1];
      if (a.Gi != 0 || c.Gi != 1)
      {
        why = "the stream's granules aren't in pairs (0 then 1) at MPEG frame " + Num(k);
        return false;
      }
      WBits data;
      MainBits(a, data);
      MainBits(c, data);
      size_t pad = (8 - data.Count() % 8) % 8;
      data.W((int)pad, 0);
      size_t len = data.B.size();
      if (len > st.MostMainBytes)
        st.MostMainBytes = (uint32_t)len;
      size_t start = k * slot >= 511 ? k * slot - 511 : 0;
      if (start < endPrev)
        start = endPrev;
      if (start + len > (k + 1) * slot)
      {
        why = "MPEG frame " + Num(k) + "'s main data (" + Num(len) + " bytes) doesn't fit its frames";
        return false;
      }
      if (space.size() < start)
        space.resize(start, 0);
      space.insert(space.end(), data.B.begin(), data.B.end());
      endPrev = start + len;
      size_t back = k * slot - start;
      if (back > st.MostBack)
        st.MostBack = (uint32_t)back;
      WBits hd;
      hd.W(11, 0x7FF);
      hd.W(2, g0.Vi);
      hd.W(2, 1);
      hd.W(1, 1);
      hd.W(4, 14);
      hd.W(2, g0.Sri);
      hd.W(1, 0);
      hd.W(1, 0);
      hd.W(2, a.Cm);
      hd.W(2, a.Me);
      hd.W(1, 0);
      hd.W(1, 1);
      hd.W(2, 0);
      hd.W(9, (uint32_t)back);
      hd.W(ch == 2 ? 3 : 5, 0);
      for (uint32_t i = 0; i < ch; ++i)
        hd.W(4, c.Scfsi[i]);
      for (Granule const* g : { &a, &c })
        for (uint32_t i = 0; i < ch; ++i)
        {
          hd.W(12, g->Sides[i].Part23);
          hd.W(32, g->Sides[i].Mid32);
          hd.W(15, g->Sides[i].Last);
        }
      if (hd.B.size() != 4 + side)
      {
        why = "an MPEG frame header came out " + Num(hd.B.size()) + " bytes";
        return false;
      }
      headers.push_back(hd.B);
    }
    // (frames are written once all main data is placed: a frame's area may hold the next frame's first bytes)
    if (space.size() < frameCount * slot)
      space.resize(frameCount * slot, 0);
    mp3.reserve(frameCount * fsize);
    for (size_t k = 0; k < frameCount; ++k)
    {
      mp3.insert(mp3.end(), headers[k].begin(), headers[k].end());
      mp3.insert(mp3.end(), space.begin() + k * slot, space.begin() + (k + 1) * slot);
    }
    st.MpegFrames = (uint32_t)frameCount;
    return true;
  }

  std::vector<uint8_t> WavBytes(std::vector<int16_t> const& pcm, uint32_t channels, uint32_t rate)
  {
    uint32_t data = (uint32_t)(pcm.size() * 2);
    std::vector<uint8_t> w(44 + (size_t)data);
    auto put32 = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) w[at + i] = (uint8_t)(v >> (8 * i)); };
    auto put16 = [&](size_t at, uint32_t v) { w[at] = (uint8_t)v; w[at + 1] = (uint8_t)(v >> 8); };
    memcpy(&w[0], "RIFF", 4);
    put32(4, 36 + data);
    memcpy(&w[8], "WAVEfmt ", 8);
    put32(16, 16);
    put16(20, 1);
    put16(22, channels);
    put32(24, rate);
    put32(28, rate * channels * 2);
    put16(32, channels * 2);
    put16(34, 16);
    memcpy(&w[36], "data", 4);
    put32(40, data);
    for (size_t k = 0; k < pcm.size(); ++k)
      put16(44 + 2 * k, (uint16_t)pcm[k]);
    return w;
  }
}
